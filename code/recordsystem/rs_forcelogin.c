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
// rs_forcelogin.c -- login enforcement loop of the legacy rs_forcelogin.c

#include "rs_local.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// legacy rs_forcelogin.h: the interval is clamped to 10 s .. 5 min
#define RS_FL_MIN_SECONDS	10
#define RS_FL_MAX_SECONDS	300

// exact messages of rs_forcelogin.h, except the login hint: the device login
// never asks for a password, so the text points at !login and the confirm page
#define RS_CMD_FORCELOGIN_WARNING		"print \"^1-> ^2You are required to login to use this server: type ^7!login^2 and confirm the code on ^7q3df.org^2. Never type a password here. \n"
#define RS_CMD_FORCELOGIN_REMOVED		"print \"^1-> ^2You have been removed from the server for not logging in.\n"
#define RS_CMD_FORCELOGIN_ACCOUNT		"print \"^1-> ^2If you don't have an account get one at http://www.q3df.org/^7 \n"
#define RS_CMD_FORCELOGIN_WARNING_CP	"cp \"Logging in is mandatory on this server\n\""

// the next check, Sys_Milliseconds() deadline
static int	rs_forcelogin_next;


static void RS_ForceLoginWarn( client_t *cl, int clientNum ) {
	rs_client_t *rscl = RS_Client( clientNum );

	if ( rscl == NULL ) {
		return;
	}

	if ( rscl->forcelogin_warned ) {
		RS_Printf( "rs_forcelogin: client[%i] already warned, kicking\n", clientNum );

		SV_SendServerCommand( cl, RS_CMD_FORCELOGIN_REMOVED );
		SV_SendServerCommand( cl, RS_CMD_FORCELOGIN_ACCOUNT );

		rscl->forcelogin_warned = qfalse;
		SV_DropClient( cl, "^7was dropped due to login enforcement." );
		return;
	}

	RS_Printf( "rs_forcelogin: client[%i] adding to warned list\n", clientNum );

	SV_SendServerCommand( cl, RS_CMD_FORCELOGIN_WARNING );
	SV_SendServerCommand( cl, RS_CMD_FORCELOGIN_WARNING_CP );
	SV_SendServerCommand( cl, RS_CMD_FORCELOGIN_ACCOUNT );
	rscl->forcelogin_warned = qtrue;

	if ( rs_cvars.forcelogin_allowspec->integer ) {
		// native replacement of the legacy "team spectator" console command
		// plus a forged GAME_CLIENT_COMMAND
		SV_SendServerCommand( NULL, "chat \"%s ^7was moved to specatators due to login enforcement.\"",
			rscl->name );
		RS_GameClientCommand( clientNum, "team spectator" );
	}
}


/*
===============
RS_ForceLoginCheck

One pass over all slots, legacy RS_forcelogin().  Only a client that is in the
world can log in: the login command is swallowed before CS_ACTIVE, a zombie is
on its way out and a bot has no account, so none of them is a candidate.
===============
*/
static void RS_ForceLoginCheck( void ) {
	int			i;
	client_t	*cl;
	rs_client_t	*rscl;

	for ( i = 0; i < sv.maxclients && i < MAX_CLIENTS; i++ ) {
		cl = svs.clients + i;
		rscl = RS_Client( i );
		if ( rscl == NULL ) {
			continue;
		}
		if ( cl->state != CS_ACTIVE || cl->netchan.remoteAddress.type == NA_BOT ) {
			if ( cl->state == CS_FREE ) {
				// a slot that was reused starts without a warning
				rscl->forcelogin_warned = qfalse;
			}
			continue;
		}

		if ( rs_cvars.forcelogin_allowspec->integer && RS_ClientIsSpectator( i ) ) {
			// spectators are not forced to login when they are allowed to
			// watch; the legacy code kept the warning, a spectator that shows
			// up in the game again is dropped on the next pass
			continue;
		}

		if ( rscl->userid == 0 ) {
			RS_ForceLoginWarn( cl, i );
		} else if ( rscl->forcelogin_warned ) {
			RS_Printf( "rs_forcelogin: client[%i] removing from warning list\n", i );
			rscl->forcelogin_warned = qfalse;
		}
	}
}


/*
===============
RS_ForceLoginFrame

Called once a frame from RS_Frame while rs_mode is RS_MODE_RUN.

The legacy loop ran when `serverTime % (1000 * seconds)` was exactly zero,
i.e. it only fired when a frame happened to land on that millisecond.  The
check is driven by the elapsed time now, so it also works for a tick rate that
does not divide the interval.
===============
*/
void RS_ForceLoginFrame( void ) {
	int			seconds;
	int			now;

	if ( rs_cvars.forcelogin == NULL || !rs_cvars.forcelogin->integer ) {
		// switching the enforcement off also drops the schedule, so enabling
		// it again checks right away (the legacy fired on the first matching
		// millisecond and could wait a whole interval)
		rs_forcelogin_next = 0;
		return;
	}
	if ( svs.clients == NULL || sv.state != SS_GAME ) {
		return;
	}

	seconds = rs_cvars.forcelogin->integer;
	if ( seconds < RS_FL_MIN_SECONDS ) {
		seconds = RS_FL_MIN_SECONDS;
	}
	if ( seconds > RS_FL_MAX_SECONDS ) {
		seconds = RS_FL_MAX_SECONDS;
	}

	now = Sys_Milliseconds();
	if ( rs_forcelogin_next != 0 && now - rs_forcelogin_next < 0 ) {
		return;
	}
	rs_forcelogin_next = now + seconds * 1000;

	RS_ForceLoginCheck();
}

#endif // USE_RECORDSYSTEM && DEDICATED
