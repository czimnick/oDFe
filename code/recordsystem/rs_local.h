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
// rs_local.h -- record system internal header

#ifndef RS_LOCAL_H
#define RS_LOCAL_H

#include <time.h>

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "../server/server.h"

#include "rs_public.h"
#include "rs_thread.h"
#include "rs_client.h"
#include "rs_jobs.h"
#include "rs_data.h"
#include "rs_record_queue.h"

// legacy rs_mode enum of rs_local.h
#define RS_MODE_RUN		0
#define RS_MODE_FREESTYLE	1
#define RS_MODE_FUN		2

// console prefixes of the legacy RS_Printf and RS_AC_PREFIX
#define RS_PRINT_PREFIX		"^7[^1m^3D^1d^7]"
#define RS_AC_PREFIX		"^7[^6AC^7]^6"

// The exact beginning of the device login code print, RS_LOGIN_DEMO_MARKER
// included: rs_cmd_login.c builds the line with it and rs_demo.c drops exactly
// that line from a server demo.  A chat text of a player whose name carries the
// marker does not start like this and stays in the demo.
#define RS_LOGIN_DEMO_CODE_PREFIX	"print \"" RS_PRINT_PREFIX " " RS_LOGIN_DEMO_MARKER

// All cvar access is main thread only.  Workers get immutable snapshots.
typedef struct rs_cvars_s {
	cvar_t	*enable;
	cvar_t	*mode;
	cvar_t	*debug;
	cvar_t	*db_threads;
	// abuse prevention, rs_init.c RS_InitCvars
	cvar_t	*anticheat;
	cvar_t	*floodlimit;
	cvar_t	*flood_max_mute_time;
	cvar_t	*flood_kick_factor;
	cvar_t	*max_client_connections;
	cvar_t	*no_firemissile;
	cvar_t	*no_new_connect;
	cvar_t	*forcelogin;
	cvar_t	*forcelogin_allowspec;
	// in-game device login, rs_cmd_login.c
	cvar_t	*login_url;		// confirm page shown to the player
	cvar_t	*login_password;	// 1 = the legacy "login <user> <pass>" is accepted
	cvar_t	*admin_message;
	cvar_t	*admin_message2;
	cvar_t	*admin_message3;
	// server demos, rs_serverdemo.c of the legacy proxy
	cvar_t	*noserverdemos;
	cvar_t	*demo_maxminutes;
	cvar_t	*demo_maxrecorders;
	// the merged automapinfo module, rs_cmd_mapinfo.c
	cvar_t	*automapinfo;
	// data backend (rs_data_backend.h): rs_data_backend, the name of the backend
	// (latched), and the API of the http backend with the CA file that
	// verifies it
	cvar_t	*data_backend;
	cvar_t	*api_url;
	cvar_t	*api_ca;
} rs_cvars_t;

extern rs_cvars_t rs_cvars;

// Main thread: set while GAME_CLIENT_COMMAND runs.  RS_GamePrint ignores every
// line in that window because the game echoes chat through G_PRINT there.
// RS_GameCommandBegin/End nest, a game command may run another one.
extern qboolean rs_game_command_active;

// qtrue when the data backed features may run: rs_enable is set and the backend
// has what it needs (RS_DataUsable).  The worker pool only exists in that case.
qboolean RS_Enabled( void );

// the id of this server as the backend knows it (the http
// backend: the one the API assigned at registration, 0 until registered)
int RS_ServerId( void );

// registers rs_say, rs_status, rs_dbtest, score and the admin commands
void RS_CommandsInit( void );


/* rs_util.c -- console output, cheat log, time strings */

// legacy RS_Printf: "[mDd]<unixtime>> <text>" on the server console
void RS_Printf( const char *fmt, ... ) FORMAT_PRINTF( 1, 2 );
// the legacy RS_ModPrintf() colour mapping, ^0 is invisible on the console
void RS_ColorZeroToWhite( char *text );
// "<baseCvar>/<fs_game>/<qpath>" as a platform path, baseCvar is
// "fs_homepath" or "fs_basepath"
void RS_BuildOSPath( char *buf, int size, const char *baseCvar, const char *qpath );
// appends one line to server<id>_cheat.log (opened by RS_CheatLogInit)
void RS_LogCheat( const char *fmt, ... ) FORMAT_PRINTF( 1, 2 );
void RS_CheatLogInit( void );
void RS_CheatLogShutdown( void );
// legacy uTime2Iso: "YYYY-MM-DD HH:MM:SS" local time
const char *RS_TimeISO( time_t when );
// legacy uDelay2Delay: a delay in seconds as "HH hours, MM minutes, SS seconds"
const char *RS_DelayToString( time_t seconds );
// legacy Iso2uTime: parses "YYYY-MM-DD [HH:MM[:SS]]", 0 when it cannot
// (qboolean, so nothing that has to stay compatible may return 1970)
time_t RS_IsoToTime( const char *text );


/* rs_security.c -- flood, forbidden commands and maps, blacklist, temp bans */

void RS_SecurityInit( void );		// loads forbidden_maps.list and the blacklist
void RS_SecurityShutdown( void );	// end of session: drop the temp ban list
// called at every map start: the mode watchdog takes the current rs_mode
void RS_SecurityMapStart( void );
void RS_SecurityModeWatchdog( void );	// map restart on an rs_mode change
// SV_DirectConnect, after the slot was refreshed: a deny string or NULL
const char *RS_SecurityConnect( client_t *cl );
// SV_ExecuteClientCommand: qtrue swallows the command
qboolean RS_SecurityFlood( client_t *cl );
qboolean RS_SecurityForbiddenCommand( client_t *cl );
qboolean RS_SecurityCallvoteForbiddenMap( client_t *cl );

// forbidden maps, rs_cmds.c commands
void RS_ForbiddenMapAdd( const char *mapname, const char *timestring );
void RS_ForbiddenMapRemove( const char *mapname );
void RS_ForbiddenMapsPrint( void );
void RS_ForbiddenMapsSave( void );	// drops outdated entries and writes the file
time_t RS_ForbiddenMapTimeout( const char *mapname );

// IP blacklist, rs_cmds.c commands
void RS_BlacklistImportCommand( void );
void RS_BlacklistExportCommand( void );
void RS_BlacklistShowCommand( void );
void RS_BlacklistAddCommand( const char *entry );
void RS_BlacklistRemoveCommand( const char *entry );
void RS_BlacklistCheckCommand( const char *entry );

// temp bans, held for the lifetime of the server process
// (a map change keeps them, a restart or a stop of the server drops them)
time_t RS_TempBanCheck( const char *ip );
void RS_TempBanAdd( const char *ip, time_t seconds );
void RS_TempBansPrint( void );
void RS_TempBansClear( void );

/* rs_anticheat.c -- usercmd clamp, stall, cheat log */

// clamp -128 axes, normalize the jump vector and drop the roll angle
void RS_FixCheatsOn( client_t *cl, usercmd_t *cmd );
void RS_StallPlayer( client_t *cl, usercmd_t *cmd );
// legacy RS_PlayerStall: stall for the given seconds, 0 unstalls
void RS_StallClient( int clientNum, int seconds );
void RS_AntiCheatBegin( client_t *cl );	// sticky spawn stall of GAME_CLIENT_BEGIN

/* rs_demo.c -- per client server demo recorder */

// RS_Frame: records one snapshot per server frame for every player that is in
// the game and saves the demo of a finished run after the overtime
void RS_DemoFrame( void );
// end of a map or a match: close every demo, the gamestate recorded next to
// the snapshots belongs to the map that is left
void RS_DemoMapEnd( void );
// map start: remove the temporary files a crash or a kill left behind
void RS_DemoMapStart( void );

/* rs_cmd_challenge.c -- the timed team challenge */

// RS_Frame: the minute ticks, the players that left and the defrag timer of
// the joined players (the legacy module ran a worker thread that slept)
void RS_ChallengeFrame( void );
// RS_MapEnd and RS_Shutdown: a challenge does not survive the map
void RS_ChallengeCancel( void );

/* rs_cmd_mapinfo.c -- the merged automapinfo module */

// RS_MapStart: arm the automatic map info of the new map (rs_automapinfo)
void RS_MapInfoMapStart( void );
// RS_Frame: print it when its delay has passed, so no worker ever sleeps
void RS_MapInfoFrame( void );

/* rs_forcelogin.c -- login enforcement loop */

void RS_ForceLoginFrame( void );

/* rs_cmd_login.c -- in-game device login (device login) */

// RS_Frame: one batch job every RS_LOGIN_POLL_MS while a code is pending
void RS_LoginFrame( void );
// disconnect, slot reset and RS_Shutdown: cancel the pending code, best effort
void RS_LoginCancel( int clientNum );
// RS_Shutdown: a poll of the old session can no longer complete
void RS_LoginSessionReset( void );

/* rs_records.c -- the record line and the delivery queue */

// RS_JobsFrame: the next delivery of the record queue, or the retry of a record
// whose backoff is over
void RS_RecordFrame( void );
// the counters of the queue (rs_status)
void RS_RecordStats( rs_record_queue_stats_t *stats );

/* rs_cmds.c: player visible text of the data side */

// the rs_say output: one chat line to everybody and the console
void RS_SayText( const char *text );
// one announcement line of a stored record
void RS_SayAnnouncement( const char *line );

/* rs_http_status.c -- the engine side of the HTTP backend */

// RS_Init: configuration from the cvars and the session; qfalse = the backend cannot work
qboolean RS_HttpStatusSetup( void );
void RS_HttpStatusShutdown( void );
// RS_Frame: queues the register-server call (start, heartbeat) when it is due
void RS_HttpStatusFrame( void );
// RS_MapStart: push the new map at once
void RS_HttpStatusMapStart( void );
// rs_status: the lines of the http backend
void RS_HttpStatusPrint( void );

/* rs_main.c: engine side helpers */

// tokenizes text and runs it as GAME_CLIENT_COMMAND for that client
qboolean RS_GameClientCommand( int clientNum, const char *text );
// rs_main.c RS_GameServerCommand() hook, sv_game.c
void RS_ScoreCapture( const char *text );

#endif // RS_LOCAL_H
