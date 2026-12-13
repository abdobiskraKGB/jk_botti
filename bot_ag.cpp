//
// JK_Botti - be more human!
//
// bot_ag.cpp
//
// Adrenaline Gamer (AG 6.6 / openAG) awareness.
//
// What the bots learn from the server:
//   sv_ag_version         -> AG server detected
//   sv_ag_gametype        -> ffa / tdm / arena / lms / lts / ctf / dom / tournament ...
//   sv_ag_gamemode        -> fallback when sv_ag_gametype is empty
//   sv_ag_match_running   -> an agstart match is running
//   mp_teamplay           -> re-checked, AG changes it with the game mode
//
// AG entities used (AG 6.6 source):
//   CTF  item_flag_team1 / item_flag_team2 (also ctf_blueflag / ctf_redflag)
//        carried_flag_team1 / carried_flag_team2, pev->aiment = carrier
//        a stolen base flag gets EF_NODRAW; team1 = "blue", team2 = "red"
//        capture = carrier touches own base flag while it is at home
//   DOM  item_dom_controlpoint, captured by touch, owner in pev->skin
//        (1 = team1, 2 = team2, 3 = nobody)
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
#include "bot_weapons.h"
#include "bot_ag.h"

extern bot_t bots[32];
extern qboolean is_team_play;
extern WAYPOINT waypoints[MAX_WAYPOINTS];
extern int num_waypoints;

cvar_t jk_botti_difficulty   = { "jk_botti_difficulty",   "0",  FCVAR_EXTDLL|FCVAR_SERVER, 0, NULL };
cvar_t jk_botti_ag_move      = { "jk_botti_ag_move",      "1",  FCVAR_EXTDLL, 1, NULL };
cvar_t jk_botti_ag_bhop      = { "jk_botti_ag_bhop",      "1",  FCVAR_EXTDLL, 1, NULL };
cvar_t jk_botti_ag_humanize  = { "jk_botti_ag_humanize",  "1",  FCVAR_EXTDLL, 1, NULL };
cvar_t jk_botti_ag_match     = { "jk_botti_ag_match",     "0",  FCVAR_EXTDLL, 0, NULL };
cvar_t jk_botti_ag_attackers = { "jk_botti_ag_attackers", "60", FCVAR_EXTDLL, 60, NULL };
cvar_t jk_botti_ag_mode      = { "jk_botti_ag_mode",      "",   FCVAR_EXTDLL, 0, NULL };

qboolean g_ag_detected = FALSE;
int g_ag_mode = AG_MODE_NONE;
qboolean g_ag_match_running = FALSE;
qboolean g_ag_bots_blocked = FALSE;

static float s_next_state_time = 0.0f;
static float s_next_objective_scan = 0.0f;

//
// CTF / DOM state
//

typedef struct
{
   qboolean home_known;
   Vector home;
   edict_t *base;       // the flag entity at home (EF_NODRAW while stolen)
   edict_t *dropped;    // flag lying somewhere else
   edict_t *carrier;    // player carrying this flag
   qboolean at_home;
   qboolean was_at_home;       // at_home on the previous scan
   edict_t *inferred_carrier;  // took the flag from its base (fallback detection)
} ag_flag_t;

static ag_flag_t s_flag[3];   // [1] = team1/blue, [2] = team2/red

#define AG_MAX_DOM_POINTS 16
static edict_t *s_dom_point[AG_MAX_DOM_POINTS];
static int s_num_dom_points = 0;

static int s_map_flag_count = 0;   // flags seen at map spawn
static int s_map_dom_count = 0;    // control points seen at map spawn


static int AG_FlagTeamFromClassname(const char *classname)
{
   if (!strcmp(classname, "item_flag_team1") || !strcmp(classname, "ctf_blueflag"))
      return 1;
   if (!strcmp(classname, "item_flag_team2") || !strcmp(classname, "ctf_redflag"))
      return 2;
   return 0;
}

qboolean AG_IsObjectiveClassname(const char *classname)
{
   if (!classname)
      return FALSE;

   return AG_FlagTeamFromClassname(classname) != 0 || !strcmp(classname, "item_dom_controlpoint");
}

void AG_RegisterCvars(void)
{
   CVAR_REGISTER(&jk_botti_difficulty);
   CVAR_REGISTER(&jk_botti_ag_move);
   CVAR_REGISTER(&jk_botti_ag_bhop);
   CVAR_REGISTER(&jk_botti_ag_humanize);
   CVAR_REGISTER(&jk_botti_ag_match);
   CVAR_REGISTER(&jk_botti_ag_attackers);
   CVAR_REGISTER(&jk_botti_ag_mode);
}

const char *AG_ModeName(int mode)
{
   switch (mode)
   {
      case AG_MODE_NONE:       return "none";
      case AG_MODE_FFA:        return "ffa";
      case AG_MODE_TDM:        return "tdm";
      case AG_MODE_ARENA:      return "arena";
      case AG_MODE_LMS:        return "lms";
      case AG_MODE_LTS:        return "lts";
      case AG_MODE_CTF:        return "ctf";
      case AG_MODE_DOM:        return "dom";
      case AG_MODE_TOURNAMENT: return "tournament";
      case AG_MODE_INSTAGIB:   return "instagib";
      default:                 return "other";
   }
}

static int AG_ParseMode(const char *s)
{
   if (!s || !*s)
      return AG_MODE_OTHER;

   // values can carry decorations like "ctf (by ...)" - check prefixes
   if (!strnicmp(s, "ffa", 3) || !strnicmp(s, "dm", 2) || !strnicmp(s, "deathmatch", 10))
      return AG_MODE_FFA;
   if (!strnicmp(s, "tdm", 3) || !strnicmp(s, "team", 4))
      return AG_MODE_TDM;
   if (!strnicmp(s, "arena", 5))
      return AG_MODE_ARENA;
   if (!strnicmp(s, "lms", 3) || !strnicmp(s, "last man", 8))
      return AG_MODE_LMS;
   if (!strnicmp(s, "lts", 3) || !strnicmp(s, "last team", 9))
      return AG_MODE_LTS;
   if (!strnicmp(s, "ctf", 3) || !strnicmp(s, "capture", 7))
      return AG_MODE_CTF;
   if (!strnicmp(s, "dom", 3))
      return AG_MODE_DOM;
   if (!strnicmp(s, "tour", 4))
      return AG_MODE_TOURNAMENT;
   if (!strnicmp(s, "insta", 5) || !strnicmp(s, "igib", 4))
      return AG_MODE_INSTAGIB;

   return AG_MODE_OTHER;
}

// sv_ag_version is registered by the game DLL's GameDLLInit, which metamod
// calls after ours, so detection is retried until it succeeds.
static void AG_Detect(void)
{
   if (g_ag_detected)
      return;

   if (CVAR_GET_POINTER("sv_ag_version") == NULL)
      return;

   g_ag_detected = TRUE;
   g_ag_mode = AG_MODE_FFA;

   UTIL_ConsolePrintf("Adrenaline Gamer detected (sv_ag_version %s).", CVAR_GET_STRING("sv_ag_version"));
}

void AG_GameInit(void)
{
   g_ag_detected = FALSE;
   g_ag_mode = AG_MODE_NONE;
   g_ag_match_running = FALSE;
   g_ag_bots_blocked = FALSE;
}

void AG_MapInit(void)
{
   memset(s_flag, 0, sizeof(s_flag));
   memset(s_dom_point, 0, sizeof(s_dom_point));
   s_num_dom_points = 0;
   s_map_flag_count = 0;
   s_map_dom_count = 0;
   s_next_state_time = 0.0f;
   s_next_objective_scan = 0.0f;

   AG_Detect();
   AG_UpdateMode();
}

void AG_OnEntitySpawn(edict_t *pent)
{
   if (FNullEnt(pent))
      return;

   AG_Detect();

   if (!g_ag_detected)
      return;

   const char *classname = STRING(pent->v.classname);
   int team = AG_FlagTeamFromClassname(classname);

   if (team)
   {
      s_map_flag_count++;

      if (!s_flag[team].home_known)
      {
         s_flag[team].home_known = TRUE;
         s_flag[team].home = pent->v.origin;
      }
   }
   else if (!strcmp(classname, "item_dom_controlpoint"))
      s_map_dom_count++;
}

void AG_UpdateMode(void)
{
   AG_Detect();

   if (!g_ag_detected)
   {
      g_ag_mode = AG_MODE_NONE;
      return;
   }

   int old_mode = g_ag_mode;
   const char *type = CVAR_GET_STRING("sv_ag_gametype");

   int mode = AG_ParseMode(type);

   if (mode == AG_MODE_OTHER)
      mode = AG_ParseMode(CVAR_GET_STRING("sv_ag_gamemode"));

   // still unknown: guess from the map
   if (mode == AG_MODE_OTHER)
   {
      if (s_map_flag_count >= 2)
         mode = AG_MODE_CTF;
      else if (s_map_dom_count >= 1)
         mode = AG_MODE_DOM;
      else
         mode = (CVAR_GET_FLOAT("mp_teamplay") > 0.0f) ? AG_MODE_TDM : AG_MODE_FFA;
   }

   g_ag_mode = mode;

   if (mode != old_mode)
   {
      CVAR_SET_STRING("jk_botti_ag_mode", AG_ModeName(mode));
      UTIL_ConsolePrintf("AG game type: %s", AG_ModeName(mode));
   }
}

qboolean AG_IsRoundBased(void)
{
   return g_ag_mode == AG_MODE_ARENA || g_ag_mode == AG_MODE_LMS || g_ag_mode == AG_MODE_LTS;
}

qboolean AG_IsSpectator(const edict_t *pEdict)
{
   if (!g_ag_detected || FNullEnt(pEdict))
      return FALSE;

   // observer mode set by StartObserver (OBS_* in iuser1)
   if (pEdict->v.iuser1 != 0)
      return TRUE;

   if (pEdict->v.flags & FL_SPECTATOR)
      return TRUE;

   // noclip + not solid + invisible while "alive" = spectating
   if (pEdict->v.movetype == MOVETYPE_NOCLIP && pEdict->v.solid == SOLID_NOT &&
       (pEdict->v.effects & EF_NODRAW) && pEdict->v.health > 0)
      return TRUE;

   return FALSE;
}

int AG_EffectiveSkillIndex(int bot_skill_index)
{
   int d = (int)jk_botti_difficulty.value;

   if (d >= 1 && d <= 5)
      return 5 - d;   // difficulty 5 -> skill index 0 (best)

   return bot_skill_index;
}

int AG_GetTeamNum(edict_t *pEdict)
{
   char teamstr[MAX_TEAMNAME_LENGTH];

   if (FNullEnt(pEdict))
      return 0;

   UTIL_GetTeam(pEdict, teamstr, sizeof(teamstr));

   if (!stricmp(teamstr, "blue"))
      return 1;
   if (!stricmp(teamstr, "red"))
      return 2;

   // other team names: position in mp_teamlist (team1 = first entry)
   char list[256];
   safe_strcopy(list, sizeof(list), CVAR_GET_STRING("mp_teamlist"));

   int num = 0;
   char *tok = strtok(list, ";");

   while (tok)
   {
      while (*tok == ' ')
         tok++;

      if (*tok)
      {
         num++;
         if (!stricmp(tok, teamstr))
            return (num <= 2) ? num : 0;
      }

      tok = strtok(NULL, ";");
   }

   return 0;
}

qboolean AG_AllowBotAdd(void)
{
   return !g_ag_bots_blocked;
}

//
// Periodic state update
//

static void AG_ApplyDifficulty(void)
{
   int d = (int)jk_botti_difficulty.value;

   if (d < 1 || d > 5)
      return;

   int idx = AG_EffectiveSkillIndex(0);

   for (int i = 0; i < 32; i++)
   {
      if (bots[i].is_used && bots[i].bot_skill != idx)
      {
         bots[i].bot_skill = idx;
         bots[i].weapon_skill = idx + 1;
      }
   }
}

static void AG_UpdateMatchState(void)
{
   g_ag_match_running = (CVAR_GET_FLOAT("sv_ag_match_running") != 0.0f);

   qboolean blocked = (jk_botti_ag_match.value <= 0.0f) &&
                      (g_ag_match_running || g_ag_mode == AG_MODE_TOURNAMENT);

   if (blocked && !g_ag_bots_blocked)
   {
      int kicked = 0;

      for (int i = 0; i < 32; i++)
      {
         if (bots[i].is_used)
         {
            BotKick(bots[i]);
            kicked++;
         }
      }

      UTIL_ConsolePrintf("AG %s: bots stay out (jk_botti_ag_match 0), removed %d bot(s).",
                         g_ag_match_running ? "match running" : "tournament mode", kicked);
   }
   else if (!blocked && g_ag_bots_blocked)
   {
      UTIL_ConsolePrintf("AG: no match running, bots may join again.");
   }

   g_ag_bots_blocked = blocked;
}

static void AG_ScanObjectives(void)
{
   for (int team = 1; team <= 2; team++)
   {
      ag_flag_t &f = s_flag[team];
      f.was_at_home = f.at_home;
      f.base = NULL;
      f.dropped = NULL;
      f.carrier = NULL;
      f.at_home = FALSE;
   }

   if (g_ag_mode == AG_MODE_CTF)
   {
      static const char *flag_names[] = { "item_flag_team1", "ctf_blueflag", "item_flag_team2", "ctf_redflag" };

      for (int n = 0; n < 4; n++)
      {
         int team = (n < 2) ? 1 : 2;
         ag_flag_t &f = s_flag[team];
         edict_t *pent = NULL;

         while ((pent = UTIL_FindEntityByClassname(pent, flag_names[n])) != NULL && !FNullEnt(pent))
         {
            if (pent->free)
               continue;

            // some versions move the flag entity itself onto the carrier
            if (!FNullEnt(pent->v.aiment) && (pent->v.aiment->v.flags & FL_CLIENT) && IsAlive(pent->v.aiment))
            {
               f.carrier = pent->v.aiment;
               continue;
            }

            if (!f.home_known)
            {
               f.home_known = TRUE;
               f.home = pent->v.origin;
            }

            qboolean visible = !(pent->v.effects & EF_NODRAW);

            if ((pent->v.origin - f.home).Length() < 48.0f)
            {
               f.base = pent;
               if (visible)
                  f.at_home = TRUE;
            }
            else if (visible)
               f.dropped = pent;
         }
      }

      static const char *carried_names[] = { "carried_flag_team1", "carried_flag_team2" };

      for (int team = 1; team <= 2; team++)
      {
         edict_t *pent = NULL;

         while ((pent = UTIL_FindEntityByClassname(pent, carried_names[team - 1])) != NULL && !FNullEnt(pent))
         {
            if (pent->free)
               continue;

            edict_t *pOwner = pent->v.aiment;

            if (!FNullEnt(pOwner) && (pOwner->v.flags & FL_CLIENT) && IsAlive(pOwner))
               s_flag[team].carrier = pOwner;
         }
      }

      // fallback: the flag left its base and nobody is shown as carrying it:
      // the enemy player standing at the base took it
      for (int team = 1; team <= 2; team++)
      {
         ag_flag_t &f = s_flag[team];

         if (f.at_home || f.dropped || f.carrier)
         {
            f.inferred_carrier = NULL;
            continue;
         }

         if (f.inferred_carrier && !IsAlive(f.inferred_carrier))
            f.inferred_carrier = NULL;

         if (!f.inferred_carrier && f.was_at_home && f.home_known)
         {
            edict_t *best = NULL;
            float best_dist = 160.0f;

            for (int i = 1; i <= gpGlobals->maxClients; i++)
            {
               edict_t *p = INDEXENT(i);

               if (FNullEnt(p) || p->free || !(p->v.flags & FL_CLIENT) || !IsAlive(p))
                  continue;

               int pt = AG_GetTeamNum(p);
               if (pt == 0 || pt == team)
                  continue;

               float d = (p->v.origin - f.home).Length();
               if (d < best_dist)
               {
                  best_dist = d;
                  best = p;
               }
            }

            f.inferred_carrier = best;
         }

         if (f.inferred_carrier)
            f.carrier = f.inferred_carrier;
      }
   }
   else if (g_ag_mode == AG_MODE_DOM)
   {
      edict_t *pent = NULL;
      s_num_dom_points = 0;

      while ((pent = UTIL_FindEntityByClassname(pent, "item_dom_controlpoint")) != NULL && !FNullEnt(pent))
      {
         if (pent->free)
            continue;

         if (s_num_dom_points < AG_MAX_DOM_POINTS)
            s_dom_point[s_num_dom_points++] = pent;
      }
   }
}

static void AG_TeamChatEvents(void);

void AG_StartFrame(void)
{
   if (s_next_state_time <= gpGlobals->time)
   {
      s_next_state_time = gpGlobals->time + 0.5f;

      // difficulty works on any HLDM server, not only AG
      AG_ApplyDifficulty();

      AG_Detect();
      if (!g_ag_detected)
         return;

      AG_UpdateMode();
      AG_UpdateMatchState();

      // AG switches teamplay with the game mode
      qboolean tp = (CVAR_GET_FLOAT("mp_teamplay") > 0.0f);
      if (tp != is_team_play)
         BotCheckTeamplay();
   }

   if ((g_ag_mode == AG_MODE_CTF || g_ag_mode == AG_MODE_DOM) && s_next_objective_scan <= gpGlobals->time)
   {
      s_next_objective_scan = gpGlobals->time + 0.2f;
      AG_ScanObjectives();
      AG_TeamChatEvents();
   }
}

//
// Objectives
//

static int AG_BotRole(bot_t &pBot, int team)
{
   // count our team's bots and find our rank among them
   int count = 0, rank = 0;
   int self = &pBot - &bots[0];

   for (int i = 0; i < 32; i++)
   {
      if (!bots[i].is_used || FNullEnt(bots[i].pEdict))
         continue;
      if (AG_GetTeamNum(bots[i].pEdict) != team)
         continue;

      if (i < self)
         rank++;
      count++;
   }

   if (count <= 1)
      return (jk_botti_ag_attackers.value > 0.0f) ? AG_ROLE_ATTACK : AG_ROLE_DEFEND;

   int attackers = (int)(count * jk_botti_ag_attackers.value / 100.0f + 0.5f);

   if (attackers < 1 && jk_botti_ag_attackers.value > 0.0f)
      attackers = 1;

   return (rank < attackers) ? AG_ROLE_ATTACK : AG_ROLE_DEFEND;
}

static qboolean AG_GetObjectiveCTF(bot_t &pBot, Vector &v_goal, edict_t *&pEntity, qboolean &urgent)
{
   edict_t *pEdict = pBot.pEdict;
   int T = AG_GetTeamNum(pEdict);

   if (T == 0)
      return FALSE;

   int E = 3 - T;
   ag_flag_t &my = s_flag[T];
   ag_flag_t &en = s_flag[E];

   pBot.ag_role = AG_BotRole(pBot, T);

   // 1. we carry their flag: bring it home
   if (en.carrier == pEdict)
   {
      urgent = TRUE;

      if (my.at_home && my.base)
      {
         v_goal = my.home;
         pEntity = my.base;
      }
      else if (my.dropped)
      {
         v_goal = my.dropped->v.origin;   // touching it returns it
         pEntity = my.dropped;
      }
      else
      {
         v_goal = my.home;                // wait at home for our flag
         pEntity = NULL;
      }

      return my.home_known || my.dropped;
   }

   // 2. our flag is lying around: return it
   if (my.dropped)
   {
      float dist = (my.dropped->v.origin - pEdict->v.origin).Length();

      if (pBot.ag_role == AG_ROLE_DEFEND || dist < 1200.0f)
      {
         urgent = TRUE;
         v_goal = my.dropped->v.origin;
         pEntity = my.dropped;
         return TRUE;
      }
   }

   // 3. they have our flag: hunt the carrier
   if (my.carrier)
   {
      float dist = (my.carrier->v.origin - pEdict->v.origin).Length();

      if (pBot.ag_role == AG_ROLE_DEFEND || dist < 1500.0f)
      {
         urgent = FALSE;
         v_goal = my.carrier->v.origin;
         pEntity = NULL;
         return TRUE;
      }
   }

   // weapons first if we only have weak ones
   if (pBot.b_only_has_weak_weapons || pBot.b_low_health)
      return FALSE;

   if (pBot.ag_role == AG_ROLE_ATTACK)
   {
      if (en.carrier)
      {
         // a teammate has it: escort
         if ((en.carrier->v.origin - pEdict->v.origin).Length() < 300.0f)
            return FALSE;

         urgent = FALSE;
         v_goal = en.carrier->v.origin;
         pEntity = NULL;
         return TRUE;
      }

      if (en.dropped)
      {
         urgent = TRUE;
         v_goal = en.dropped->v.origin;
         pEntity = en.dropped;
         return TRUE;
      }

      if (en.at_home && en.base)
      {
         urgent = FALSE;
         v_goal = en.home;
         pEntity = en.base;
         return TRUE;
      }

      return FALSE;
   }

   // defender: stay around the base, free to fight and grab items nearby
   if (my.home_known && (my.home - pEdict->v.origin).Length() > 450.0f)
   {
      urgent = FALSE;
      v_goal = my.home;
      pEntity = NULL;
      return TRUE;
   }

   return FALSE;
}

static qboolean AG_GetObjectiveDOM(bot_t &pBot, Vector &v_goal, edict_t *&pEntity, qboolean &urgent)
{
   edict_t *pEdict = pBot.pEdict;
   int T = AG_GetTeamNum(pEdict);

   if (T == 0 || s_num_dom_points == 0)
      return FALSE;

   if (pBot.b_only_has_weak_weapons && pBot.f_bot_spawn_time + 3.0f > gpGlobals->time)
      return FALSE;   // grab something at spawn first

   pBot.ag_role = AG_BotRole(pBot, T);

   edict_t *best = NULL;
   float best_dist = 1e9f;
   int owned = 0;

   for (int i = 0; i < s_num_dom_points; i++)
   {
      edict_t *p = s_dom_point[i];

      if (FNullEnt(p) || p->free)
         continue;

      if (p->v.skin == T)
      {
         owned++;
         continue;
      }

      float d = (p->v.origin - pEdict->v.origin).Length();

      if (d < best_dist)
      {
         best_dist = d;
         best = p;
      }
   }

   // defenders guard an owned point (spread by bot index) when possible
   if (pBot.ag_role == AG_ROLE_DEFEND && owned > 0)
   {
      int pick = (&pBot - &bots[0]) % owned;

      for (int i = 0; i < s_num_dom_points; i++)
      {
         edict_t *p = s_dom_point[i];

         if (FNullEnt(p) || p->free || p->v.skin != T)
            continue;

         if (pick-- == 0)
         {
            if ((p->v.origin - pEdict->v.origin).Length() < 300.0f)
               return FALSE;   // on guard, fight normally

            urgent = FALSE;
            v_goal = p->v.origin;
            pEntity = NULL;
            return TRUE;
         }
      }
   }

   if (!best)
      return FALSE;

   urgent = (best_dist < 800.0f);
   v_goal = best->v.origin;
   pEntity = best;
   return TRUE;
}

qboolean AG_GetObjective(bot_t &pBot, Vector &v_goal, edict_t *&pEntity, qboolean &urgent)
{
   pEntity = NULL;
   urgent = FALSE;

   if (g_ag_mode == AG_MODE_CTF)
      return AG_GetObjectiveCTF(pBot, v_goal, pEntity, urgent);

   if (g_ag_mode == AG_MODE_DOM)
      return AG_GetObjectiveDOM(pBot, v_goal, pEntity, urgent);

   return FALSE;
}

static void AG_ClearObjectiveGoal(bot_t &pBot)
{
   if (pBot.wpt_goal_type == WPT_GOAL_OBJECTIVE)
   {
      pBot.waypoint_goal = -1;
      pBot.wpt_goal_type = WPT_GOAL_NONE;
      pBot.f_waypoint_goal_time = 0.0f;
   }

   pBot.ag_objective_ent = NULL;
   pBot.ag_objective_urgent = FALSE;
}

qboolean AG_UpdateObjectiveGoal(bot_t &pBot)
{
   if (g_ag_mode != AG_MODE_CTF && g_ag_mode != AG_MODE_DOM)
      return FALSE;

   if (pBot.ag_objective_time > gpGlobals->time)
      return (pBot.wpt_goal_type == WPT_GOAL_OBJECTIVE);

   pBot.ag_objective_time = gpGlobals->time + 0.75f;

   Vector v_goal;
   edict_t *pEntity = NULL;
   qboolean urgent = FALSE;

   if (!AG_GetObjective(pBot, v_goal, pEntity, urgent))
   {
      AG_ClearObjectiveGoal(pBot);
      return FALSE;
   }

   // a health emergency wins over a non-urgent objective
   if (!urgent && pBot.wpt_goal_type == WPT_GOAL_HEALTH && pBot.waypoint_goal != -1)
      return FALSE;

   int index = WaypointFindNearest(v_goal, pBot.pEdict, 600.0f, TRUE);

   if (index == -1)
      index = WaypointFindNearest(v_goal, pBot.pEdict, 800.0f, FALSE);

   if (index == -1)
   {
      AG_ClearObjectiveGoal(pBot);
      return FALSE;
   }

   if (pBot.waypoint_goal != index || pBot.wpt_goal_type != WPT_GOAL_OBJECTIVE)
      BotTrace(pBot, "ag: objective %s wpt=%d%s role=%s", AG_ModeName(g_ag_mode), index,
               urgent ? " urgent" : "", pBot.ag_role == AG_ROLE_ATTACK ? "attack" : "defend");

   pBot.waypoint_goal = index;
   pBot.wpt_goal_type = WPT_GOAL_OBJECTIVE;
   pBot.ag_objective_ent = pEntity;
   pBot.ag_objective_urgent = urgent;

   // keep the generic goal picker away until the next objective update;
   // non-urgent objectives may still be interrupted by chasing an enemy
   pBot.f_waypoint_goal_time = gpGlobals->time + (urgent ? 1.0f : 0.25f);

   return TRUE;
}

qboolean AG_SteerToObjective(bot_t &pBot)
{
   edict_t *pEdict = pBot.pEdict;
   edict_t *pTarget = pBot.ag_objective_ent;

   if (pBot.wpt_goal_type != WPT_GOAL_OBJECTIVE || FNullEnt(pTarget) || pTarget->free)
      return FALSE;

   if (pTarget->v.effects & EF_NODRAW)
      return FALSE;

   Vector v_to = pTarget->v.origin - pEdict->v.origin;

   if (v_to.Make2D().Length() > 220.0f || fabs(v_to.z) > 64.0f)
      return FALSE;

   TraceResult tr;
   UTIL_TraceLine(pEdict->v.origin + pEdict->v.view_ofs, pTarget->v.origin + Vector(0, 0, 8),
                  ignore_monsters, pEdict, &tr);

   if (tr.flFraction < 1.0f && tr.pHit != pTarget)
      return FALSE;

   Vector v_angles = UTIL_VecToAngles(v_to);

   pEdict->v.ideal_yaw = v_angles.y;
   BotFixIdealYaw(pEdict);

   pBot.f_move_speed = pBot.f_max_speed;
   pBot.f_strafe_direction = 0.0f;
   pBot.f_strafe_time = gpGlobals->time + 0.3f;

   return TRUE;
}

// While shooting, keep moving towards an urgent objective (flag carrier
// running home, returning our flag). Aim stays on the enemy.
qboolean AG_CombatNavigate(bot_t &pBot)
{
   edict_t *pEdict = pBot.pEdict;

   if (!pBot.ag_objective_urgent || pBot.wpt_goal_type != WPT_GOAL_OBJECTIVE)
      return FALSE;

   float saved_yaw = pEdict->v.ideal_yaw;
   float saved_pitch = pEdict->v.idealpitch;

   qboolean ok = BotHeadTowardWaypoint(pBot);

   pEdict->v.ideal_yaw = saved_yaw;
   pEdict->v.idealpitch = saved_pitch;

   if (!ok || pBot.curr_waypoint_index == -1)
      return FALSE;

   Vector v_to = pBot.waypoint_origin - pEdict->v.origin;

   // close to the thing itself: go straight for it
   if (!FNullEnt(pBot.ag_objective_ent) && !pBot.ag_objective_ent->free &&
       (pBot.ag_objective_ent->v.origin - pEdict->v.origin).Make2D().Length() < 220.0f)
      v_to = pBot.ag_objective_ent->v.origin - pEdict->v.origin;

   Vector2D d = v_to.Make2D();
   float l = d.Length();

   if (l < 1.0f)
      return FALSE;

   pBot.agm_override = TRUE;
   pBot.agm_override_dx = d.x / l;
   pBot.agm_override_dy = d.y / l;

   return TRUE;
}


//
// ---------------------------------------------------------------------------
// "Pro player" behaviour
// ---------------------------------------------------------------------------
//

qboolean AG_IsHunting(const bot_t &pBot)
{
   return pBot.f_hunt_time > gpGlobals->time;
}

// Enemy just went out of sight: go after him, the better the bot the longer.
void AG_StartHunt(bot_t &pBot, const Vector &v_last_seen, const Vector &v_enemy_velocity)
{
   if (jk_botti_ag_humanize.value <= 0.0f)
      return;

   if (v_last_seen.x < -90000.0f)
      return;   // no valid position

   // where he was heading: a little ahead of the last seen spot
   Vector v_vel = v_enemy_velocity;
   v_vel.z = 0;

   pBot.v_hunt_origin = v_last_seen + v_vel * 0.3f;
   pBot.f_hunt_time = gpGlobals->time + (4.0f - 0.5f * pBot.bot_skill);

   // pick a new route at the next waypoint
   if (pBot.wpt_goal_type != WPT_GOAL_OBJECTIVE || !pBot.ag_objective_urgent)
      pBot.f_waypoint_goal_time = 0.0f;

   BotTrace(pBot, "hunt: start %.0f,%.0f,%.0f for %.1fs", pBot.v_hunt_origin.x, pBot.v_hunt_origin.y,
            pBot.v_hunt_origin.z, pBot.f_hunt_time - gpGlobals->time);
}

qboolean AG_HuntUpdateGoal(bot_t &pBot)
{
   if (!AG_IsHunting(pBot) || pBot.pBotEnemy != NULL)
      return FALSE;

   // health first when it's critical
   if (pBot.b_low_health)
      return FALSE;

   // reached the spot: done
   if ((pBot.v_hunt_origin - pBot.pEdict->v.origin).Length() < 96.0f)
   {
      pBot.f_hunt_time = 0.0f;
      return FALSE;
   }

   int index = WaypointFindNearest(pBot.v_hunt_origin, pBot.pEdict, 500.0f, TRUE);

   if (index == -1)
      index = WaypointFindNearest(pBot.v_hunt_origin, pBot.pEdict, 700.0f, FALSE);

   if (index == -1)
      return FALSE;

   pBot.waypoint_goal = index;
   pBot.wpt_goal_type = WPT_GOAL_ENEMY;
   pBot.f_waypoint_goal_time = gpGlobals->time + 0.5f;

   return TRUE;
}

// Crosshair placement: while walking to where the enemy vanished, look there.
// Movement keeps going to the waypoint (world-space override).
void AG_HuntLook(bot_t &pBot)
{
   edict_t *pEdict = pBot.pEdict;

   if (!AG_IsHunting(pBot) || pBot.pBotEnemy != NULL || jk_botti_ag_move.value <= 0.0f)
      return;

   if (pBot.b_on_ladder || pBot.b_in_water || pBot.curr_waypoint_index == -1)
      return;

   if (!FNullEnt(pBot.pBotPickupItem))
      return;   // going for an item: look at it

   if (waypoints[pBot.curr_waypoint_index].flags & (W_FL_LADDER | W_FL_LIFT_START | W_FL_LIFT_END | W_FL_DOOR | W_FL_CROUCH))
      return;

   Vector v_look = pBot.v_hunt_origin + Vector(0, 0, 20) - (pEdict->v.origin + pEdict->v.view_ofs);
   Vector v_walk = pBot.waypoint_origin - pEdict->v.origin;

   float look_dist = v_look.Length();
   if (look_dist < 64.0f || look_dist > 1500.0f)
      return;

   Vector2D walk2 = v_walk.Make2D();
   float walk_len = walk2.Length();
   if (walk_len < 1.0f)
      return;
   walk2 = walk2 / walk_len;

   Vector2D look2 = v_look.Make2D();
   float look_len = look2.Length();
   if (look_len < 1.0f)
      return;
   look2 = look2 / look_len;

   // don't walk backwards to look behind
   if (DotProduct(walk2, look2) < -0.2f)
      return;

   Vector v_angles = UTIL_VecToAngles(v_look);

   pEdict->v.ideal_yaw = v_angles.y;
   pEdict->v.idealpitch = -v_angles.x;
   BotFixIdealYaw(pEdict);
   BotFixIdealPitch(pEdict);

   pBot.agm_override = TRUE;
   pBot.agm_override_dx = walk2.x;
   pBot.agm_override_dy = walk2.y;
}

// Hold the best general purpose gun between fights (AG players never walk
// around with the crowbar out). Order: mp5, shotgun, 357, gauss, crossbow, egon, glock.
void AG_ReadyWeapon(bot_t &pBot)
{
   static const int prefer[] = {
      VALVE_WEAPON_MP5, VALVE_WEAPON_SHOTGUN, VALVE_WEAPON_PYTHON, VALVE_WEAPON_GAUSS,
      VALVE_WEAPON_CROSSBOW, VALVE_WEAPON_EGON, VALVE_WEAPON_GLOCK, 0
   };

   edict_t *pEdict = pBot.pEdict;

   if (jk_botti_ag_humanize.value <= 0.0f || pBot.pBotEnemy != NULL)
      return;

   if (pBot.f_ready_weapon_time > gpGlobals->time)
      return;

   pBot.f_ready_weapon_time = gpGlobals->time + 0.5f;

   // just fought: give the weapon logic a moment, and never cancel charging
   if (pBot.f_bot_see_enemy_time > 0 && pBot.f_bot_see_enemy_time + 1.0f > gpGlobals->time)
      return;
   if (pBot.f_primary_charging > 0 || pBot.f_secondary_charging > 0)
      return;
   if (pBot.f_satchel_detonate_time > 0 || pBot.b_use_health_station || pBot.b_use_HEV_station)
      return;
   if (pEdict->v.button & (IN_ATTACK | IN_ATTACK2))
      return;

   for (int p = 0; prefer[p]; p++)
   {
      for (int i = 0; weapon_select[i].iId; i++)
      {
         const bot_weapon_select_t &sel = weapon_select[i];

         if (sel.iId != prefer[p])
            continue;
         if (!IsValidToFireAtTheMoment(pBot, sel) || !IsValidWeaponChoose(pBot, sel))
            continue;
         if (!IsValidPrimaryAttack(pBot, sel, 0.0, 0.0, TRUE) &&
             !IsValidSecondaryAttack(pBot, sel, 0.0, 0.0, TRUE))
            continue;

         if (pBot.current_weapon.iId != sel.iId)
         {
            UTIL_SelectItem(pEdict, sel.weapon_name);
            pBot.current_weapon_index = -1;
            BotTrace(pBot, "wsel: ready %s", sel.weapon_name);
         }

         return;
      }
   }
}

//
// Team messages: few, only about things that matter (CTF flag events).
//

static float s_team_chat_time[3];

static void AG_TeamSay(bot_t &pBot, const char *msg)
{
   int team = AG_GetTeamNum(pBot.pEdict);

   if (team < 1 || team > 2)
      return;

   // one message per team every 12 seconds, one per bot every 30
   if (s_team_chat_time[team] > gpGlobals->time || pBot.f_ag_chat_time > gpGlobals->time)
      return;

   s_team_chat_time[team] = gpGlobals->time + 12.0f;
   pBot.f_ag_chat_time = gpGlobals->time + 30.0f;

   char text[128];
   safe_strcopy(text, sizeof(text), msg);
   UTIL_HostSay(pBot.pEdict, 1, text);   // same path as jk_botti's own chat
}

static void AG_TeamChatEvents(void)
{
   static edict_t *s_last_carrier[3];   // carrier of flag [team]
   static const char *got_flag[] = { "got their flag, cover me", "flag taken, coming home", "i have it, escort me" };
   static const char *lost_flag[] = { "our flag is taken!", "they have our flag, intercept", "flag gone, get him" };

   if (g_ag_mode != AG_MODE_CTF)
   {
      s_last_carrier[1] = s_last_carrier[2] = NULL;
      return;
   }

   for (int flag_team = 1; flag_team <= 2; flag_team++)
   {
      edict_t *carrier = s_flag[flag_team].carrier;

      if (carrier && carrier != s_last_carrier[flag_team])
      {
         // a bot of the other team just took this flag
         for (int i = 0; i < 32; i++)
         {
            if (bots[i].is_used && bots[i].pEdict == carrier)
            {
               AG_TeamSay(bots[i], got_flag[RANDOM_LONG2(0, 2)]);
               break;
            }
         }

         // and one bot of the flag's team calls it out
         for (int i = 0; i < 32; i++)
         {
            if (bots[i].is_used && !FNullEnt(bots[i].pEdict) &&
                AG_GetTeamNum(bots[i].pEdict) == flag_team && IsAlive(bots[i].pEdict))
            {
               AG_TeamSay(bots[i], lost_flag[RANDOM_LONG2(0, 2)]);
               break;
            }
         }
      }

      s_last_carrier[flag_team] = carrier;
   }
}
