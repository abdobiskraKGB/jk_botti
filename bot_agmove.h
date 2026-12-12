//
// JK_Botti - be more human!
//
// bot_agmove.h
//

#ifndef BOT_AGMOVE_H
#define BOT_AGMOVE_H

// Reset movement-layer state (on spawn).
void BotAGMoveReset(bot_t &pBot);

// Called right after the aim update and right before pfnRunPlayerMove.
//   yaw_before : view yaw the bot used when it decided forward/side moves
//   forwardmove/sidemove/buttons : in = bot intent, out = what to send
void BotAGMovement(bot_t &pBot, float yaw_before, float &forwardmove, float &sidemove, unsigned short &buttons);

#endif // BOT_AGMOVE_H
