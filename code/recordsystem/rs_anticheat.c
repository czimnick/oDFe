/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
// rs_anticheat.c -- usercmd clamp (legacy FixCheats), stall and cheat log

#include "rs_local.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// The legacy CheckMinus128() reported a streak once it lasted longer than 40
// frames (320 ms at 125 fps); shorter streaks happen to good players.
#define RS_AC_STRIKES	40

// legacy RS_STALL_MAX_SECONDS of rs_cmds.h, keeps the deadline inside 2^31 ms
#define RS_STALL_MAX_SECONDS	3600

// which correction the anticheat had to apply to a usercmd
#define RS_UC_NONE		0
#define RS_UC_MINUS128	1	// a movement axis below -127
#define RS_UC_LOWMOVEUP	2	// a reduced jump vector (jump script)


/*
===============
RS_CheatUsercmd

Counts the streak of corrected usercmds and reports it once, like the legacy
CheckMinus128()/CheckLowMoveup() pair.  A -128 axis cannot come in over the
network any more: MSG_ReadDeltaUsercmdKey() of the engine already clamps it
while decoding.  The protection stays for every other caller of
SV_ClientThink (bots, and a future path that feeds a usercmd back).
===============
*/
static void RS_CheatUsercmd( rs_client_t *rscl, const usercmd_t *cmd, int kind ) {
	const char *map;
	char iso[64];

	if ( rscl == NULL ) {
		return;
	}

	if ( kind == RS_UC_NONE ) {
		rscl->clamp_frames = 0;
		rscl->clamp_kind = RS_UC_NONE;
		return;
	}

	if ( kind != rscl->clamp_kind ) {
		rscl->clamp_kind = kind;
		rscl->clamp_frames = 0;
	}

	rscl->clamp_frames++;
	if ( rscl->clamp_frames != RS_AC_STRIKES + 1 ) {
		return;
	}

	map = Cvar_VariableString( "mapname" );
	Q_strncpyz( iso, RS_TimeISO( time( NULL ) ), sizeof( iso ) );

	if ( kind == RS_UC_MINUS128 ) {
		// exact line of the legacy CheckMinus128(), the values shown are the
		// ones the game sees, i.e. after the clamp
		RS_Printf( "%s [%s] Player [userid=%4i] \"%s^6\" is using -128 (f[%4i], r[%4i], u[%4i]) for %i frames in a row on %s\n",
			RS_AC_PREFIX, iso, rscl->userid, rscl->name,
			cmd->forwardmove, cmd->rightmove, cmd->upmove, rscl->clamp_frames, map );

		if ( rscl->userid != 0 ) {
			// the legacy cheat log only got lines of logged in players
			RS_LogCheat( "[%s] [userid=%4i] \"%s\" is using -128 (forward[%4i], right[%4i], up[%4i]) for %i frames in a row on %s\n",
				iso, rscl->userid, rscl->name,
				cmd->forwardmove, cmd->rightmove, cmd->upmove, rscl->clamp_frames, map );
		}
		return;
	}

	// the report of the legacy CheckLowMoveup(), which was commented out there:
	// the console line stays, the cheat log does not get a line for a jump
	// vector that may just be an unlucky client
	RS_Printf( "%s [%s] Player [userid=%4i] \"%s^6\" is using low moveup (f[%4i], r[%4i], u[%4i]) for %i frames in a row on %s\n",
		RS_AC_PREFIX, iso, rscl->userid, rscl->name,
		cmd->forwardmove, cmd->rightmove, cmd->upmove, rscl->clamp_frames, map );
}


/*
===============
RS_FixCheats

legacy FixCheats() of rs_server_iface.c: a movement axis below -127 (-128 is
the value the client movement code treats as a cheat) is clamped, a non zero
jump axis is forced to +-127 so that no reduced moveup vector gets through,
and the roll angle is removed.  Returns which correction was needed.
===============
*/
static int RS_FixCheats( usercmd_t *cmd ) {
	int kind = RS_UC_NONE;

	// legacy IsLowMoveupUserCmd(): a jump script reduces the upmove vector to
	// keep some acceleration while the jump button is held, 0 < |upmove| < 64.
	// A walking jump sends +-64 and was never a finding.
	if ( cmd->upmove > -64 && cmd->upmove < 64 && cmd->upmove != 0 ) {
		kind = RS_UC_LOWMOVEUP;
	}

	// -128 on every axis, upmove included, is the cheat value
	if ( cmd->forwardmove < -127 ) {
		cmd->forwardmove = -127;
		kind = RS_UC_MINUS128;
	}
	if ( cmd->rightmove < -127 ) {
		cmd->rightmove = -127;
		kind = RS_UC_MINUS128;
	}
	if ( cmd->upmove < -127 ) {
		cmd->upmove = -127;
		kind = RS_UC_MINUS128;
	}

	// the game only gets a full jump vector
	if ( cmd->upmove > 0 ) {
		cmd->upmove = 127;
	} else if ( cmd->upmove < 0 ) {
		cmd->upmove = -127;
	}

	// roll is only sent by scripted clients
	cmd->angles[2] = 0;

	return kind;
}


void RS_FixCheatsOn( client_t *cl, usercmd_t *cmd ) {
	RS_CheatUsercmd( RS_Client( RS_ClientNum( cl ) ), cmd, RS_FixCheats( cmd ) );
}


/*
===============
RS_StallPlayer

legacy StallPlayer() of rs_server_iface.c.  cl->stalled is the
Sys_Milliseconds() deadline, 0 means "not stalled"; the comparison has to stay
in 32 bits because Sys_Milliseconds() wraps negative after ~24.8 days.
===============
*/
void RS_StallPlayer( client_t *cl, usercmd_t *cmd ) {
	rs_client_t		*rscl;
	unsigned int	now;

	if ( cl == NULL || cmd == NULL ) {
		return;
	}
	rscl = RS_Client( RS_ClientNum( cl ) );
	if ( rscl == NULL || rscl->stalled == 0 ) {
		return;
	}

	now = (unsigned int)Sys_Milliseconds();
	if ( (int)( rscl->stalled - now ) <= 0 ) {
		// expired, do not let it come back after a wrap
		rscl->stalled = 0;
		return;
	}

	cmd->forwardmove = 0;
	cmd->upmove = 0;
	cmd->rightmove = 0;
}


/*
===============
RS_StallClient

legacy RS_PlayerStall() of rs_cmds.c, used by the "stall" command and by the
sticky spawn stall.
===============
*/
static void RS_SetStall( int clientNum, int seconds, qboolean verbose ) {
	rs_client_t		*rscl;
	unsigned int	deadline;

	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		if ( verbose ) {
			RS_Printf( "Cannot stall client %i: out of range.\n", clientNum );
		}
		return;
	}
	rscl = RS_Client( clientNum );
	if ( rscl == NULL || !rscl->connected ) {
		if ( verbose ) {
			RS_Printf( "Selected client is not active\n" );
		}
		return;
	}

	if ( seconds <= 0 ) {
		rscl->stalled = 0;
		if ( verbose ) {
			RS_Printf( "Unstalled %s^7(%i).\n", rscl->name, clientNum );
		}
		return;
	}
	if ( seconds > RS_STALL_MAX_SECONDS ) {
		seconds = RS_STALL_MAX_SECONDS;
	}

	// unsigned math wraps cleanly, 0 means "not stalled"
	deadline = (unsigned int)Sys_Milliseconds() + (unsigned int)seconds * 1000u;
	rscl->stalled = deadline ? deadline : 1;
	if ( verbose ) {
		RS_Printf( "Stalled %s^7(%i) for %i seconds.\n", rscl->name, clientNum, seconds );
	}
}


void RS_StallClient( int clientNum, int seconds ) {
	RS_SetStall( clientNum, seconds, qtrue );
}


/*
===============
RS_AntiCheatBegin

The legacy proxy stalled every client for one second in GAME_CLIENT_BEGIN.
A client that was in the world before keeps its previous usercmd until the
new spawn arrives, and that stale cmd used to be able to move the player.
===============
*/
void RS_AntiCheatBegin( client_t *cl ) {
	int clientNum = RS_ClientNum( cl );

	if ( clientNum < 0 ) {
		return;
	}
	RS_SetStall( clientNum, 1, qfalse );
}

#endif // USE_RECORDSYSTEM && DEDICATED
