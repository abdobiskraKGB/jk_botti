//
// JK_Botti - be more human!
//
// bot_ag.h
//
// Adrenaline Gamer (AG 6.6 / openAG) awareness: game type detection, match
// handling, spectators, CTF / Domination objectives and server cvars.
//

#ifndef BOT_AG_H
#define BOT_AG_H

// game types, read from sv_ag_gametype (fallback: sv_ag_gamemode)
#define AG_MODE_NONE        0   // not an AG server
#define AG_MODE_FFA         1
#define AG_MODE_TDM         2
#define AG_MODE_ARENA       3
#define AG_MODE_LMS         4
#define AG_MODE_LTS         5
#define AG_MODE_CTF         6
#define AG_MODE_DOM         7
#define AG_MODE_TOURNAMENT  8
#define AG_MODE_INSTAGIB    9
#define AG_MODE_OTHER       10

// bot roles in objective modes
#define AG_ROLE_ATTACK  0
#define AG_ROLE_DEFEND  1

// server cvars (registered in Meta_Attach)
extern cvar_t jk_botti_difficulty;     // 0 = per-bot skill, 1 (easy) .. 5 (hardest) = force all bots
extern cvar_t jk_botti_ag_move;        // 1 = AG movement layer (steering, bhop)
extern cvar_t jk_botti_ag_bhop;        // 0 = never, 1 = by skill, 2 = always when the path allows
extern cvar_t jk_botti_ag_humanize;    // 1 = no random jumps/ducks/pauses/strafes
extern cvar_t jk_botti_ag_match;       // 0 = bots leave/stay out of agstart matches and tournament mode
extern cvar_t jk_botti_ag_attackers;   // percent of a team's bots that attack in CTF/DOM
extern cvar_t jk_botti_ag_mode;        // read-only: detected game type

extern qboolean g_ag_detected;         // AG server (sv_ag_version exists)
extern int g_ag_mode;                  // AG_MODE_*
extern qboolean g_ag_match_running;    // sv_ag_match_running != 0
extern qboolean g_ag_bots_blocked;     // bots must not play right now (match without permission)

void AG_RegisterCvars(void);
void AG_GameInit(void);                // GameDLLInit: detect AG
void AG_MapInit(void);                 // worldspawn: reset per-map state
void AG_OnEntitySpawn(edict_t *pent);  // Spawn_Post: remember flag homes etc.
void AG_UpdateMode(void);              // re-read game type cvars
void AG_StartFrame(void);              // once per server frame (throttled inside)

const char *AG_ModeName(int mode);
qboolean AG_IsRoundBased(void);        // arena, lms, lts
qboolean AG_IsSpectator(const edict_t *pEdict);
qboolean AG_IsObjectiveClassname(const char *classname);

// difficulty / skill
int AG_EffectiveSkillIndex(int bot_skill_index);

// team helpers (CTF / DOM use "blue" = 1, "red" = 2)
int AG_GetTeamNum(edict_t *pEdict);

// objective for the bot (CTF / DOM). Returns TRUE and fills v_goal (and
// pEntity, the thing to touch, may be NULL) when the bot should go somewhere.
qboolean AG_GetObjective(bot_t &pBot, Vector &v_goal, edict_t *&pEntity, qboolean &urgent);

// Navigation hook: called from BotHeadTowardWaypointFindNextRoute.
// Sets an objective waypoint goal when one applies. Returns TRUE if set.
qboolean AG_UpdateObjectiveGoal(bot_t &pBot);

// Navigation hook: when the objective entity is close and visible, steer
// straight onto it (waypoints rarely sit exactly on a flag / point).
qboolean AG_SteerToObjective(bot_t &pBot);

// While shooting: keep moving towards an urgent objective (aim unchanged).
qboolean AG_CombatNavigate(bot_t &pBot);

// "Pro player" helpers
void AG_StartHunt(bot_t &pBot, const Vector &v_last_seen, const Vector &v_enemy_velocity);
qboolean AG_HuntUpdateGoal(bot_t &pBot);   // navigation: go where the enemy was last seen
void AG_HuntLook(bot_t &pBot);             // pre-aim at that spot while walking there
void AG_ReadyWeapon(bot_t &pBot);          // switch to the best gun when no enemy is around
qboolean AG_IsHunting(const bot_t &pBot);

// Bot management hooks
qboolean AG_AllowBotAdd(void);

#endif // BOT_AG_H
