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
// rs_main.c -- record system init, session shutdown, frame and hooks

#include "rs_local.h"
#include "rs_data_backend.h"
#include "rs_http.h"

#if !defined( _WIN32 )
#include <signal.h>

// set by code/unix/linux_signals.c before it tears the server down from the
// crash handler; the record system must not take its locks in that context
extern qboolean	signalcaught;
#endif

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

rs_cvars_t	rs_cvars;
qboolean	rs_game_command_active;
// nesting depth of RS_GameCommandBegin/End, see there
static int	rs_game_command_depth;

// once per process, RS_Init starts the runtime, RS_ProcessShutdown ends it.
// RS_Shutdown only ends the current session and leaves the runtime usable, so
// a new map after a Com_Error drop starts with working worker threads.
static qboolean	rs_initialized;


qboolean RS_Enabled( void ) {
	if ( rs_cvars.enable == NULL ) {
		return qfalse;
	}
	return ( rs_cvars.enable->integer && RS_DataUsable() ) ? qtrue : qfalse;
}


int RS_ServerId( void ) {
	return RS_DataServerId();
}



/*
===============
RS_Init

Called from SV_Init, once per process, so cvars and console commands are
usable here.
===============
*/
void RS_Init( void ) {
	int threads;

	if ( rs_initialized ) {
		return;
	}
	rs_initialized = qtrue;

	rs_cvars.enable = Cvar_Get( "rs_enable", "1", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.enable, "Enable the built-in record system." );

	rs_cvars.mode = Cvar_Get( "rs_mode", "0", CVAR_ARCHIVE_ND );
	Cvar_CheckRange( rs_cvars.mode, "0", "2", CV_INTEGER );
	Cvar_SetDescription( rs_cvars.mode, "Record system mode: 0 = run (store records), 1 = freestyle, 2 = fun." );

	rs_cvars.debug = Cvar_Get( "rs_debug", "0", 0 );
	Cvar_SetDescription( rs_cvars.debug, "Record system debug output level." );

	// the data backend, by name (rs_data_backend.h): http (the API of q3df.org, no
	// credentials of a data store on the server) or null (no data).  Read once at start.
	rs_cvars.data_backend = Cvar_Get( "rs_data_backend", RS_DATA_BACKEND_DEFAULT, CVAR_LATCH | CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.data_backend, "Data backend of the record system: http or null (takes effect at the next start)." );
	rs_cvars.api_url = Cvar_Get( "rs_api_url", "https://q3df.org/api/ingame", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.api_url, "Base URL of the q3df.org in-game API (http backend, https only; http is accepted for localhost)." );
	rs_cvars.api_ca = Cvar_Get( "rs_api_ca", "", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.api_ca, "CA bundle file (PEM) that verifies the API server, empty = the library default." );

	rs_cvars.db_threads = Cvar_Get( "rs_db_threads", "2", CVAR_LATCH | CVAR_ARCHIVE_ND );
	Cvar_CheckRange( rs_cvars.db_threads, "1", "8", CV_INTEGER );
	Cvar_SetDescription( rs_cvars.db_threads, "Number of data worker threads (API calls in parallel)." );

	// abuse prevention, names and defaults of rs_init.c RS_InitCvars().
	// rs_floodlimit was never registered there, the default was whatever the
	// server config set; 0 keeps the flood limit off like the legacy code.
	rs_cvars.anticheat = Cvar_Get( "rs_anticheat", "1", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.anticheat, "Clamp cheat usercmds (-128, low moveup, roll)." );

	rs_cvars.floodlimit = Cvar_Get( "rs_floodlimit", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.floodlimit, "Chat lines per second before a player is muted, 0 = off." );

	rs_cvars.flood_max_mute_time = Cvar_Get( "rs_floodMaxMuteTime", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.flood_max_mute_time, "Cap of the flood mute in seconds, 0 = no limit." );

	rs_cvars.flood_kick_factor = Cvar_Get( "rs_floodKickFactor", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.flood_kick_factor, "Kick a player that keeps flooding while muted, 0 = never." );

	rs_cvars.max_client_connections = Cvar_Get( "rs_maxClientConnections", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.max_client_connections, "Connections allowed per IP address, 0 = no limit." );

	rs_cvars.no_firemissile = Cvar_Get( "rs_noFiremissile", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.no_firemissile, "Deactivate the defrag firemissile command." );

	rs_cvars.no_new_connect = Cvar_Get( "rs_noNewConnect", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.no_new_connect, "Refuse new connections, let the server die out." );

	rs_cvars.forcelogin = Cvar_Get( "rs_forcelogin", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.forcelogin, "Seconds between login checks, 0 = off (10..300 are used)." );

	rs_cvars.forcelogin_allowspec = Cvar_Get( "rs_forcelogin_allowspec", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.forcelogin_allowspec, "Do not force spectators to log in." );

	rs_cvars.login_url = Cvar_Get( "rs_login_url", "https://q3df.org/link", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.login_url, "Page the device login code has to be confirmed on." );

	rs_cvars.login_password = Cvar_Get( "rs_login_password", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.login_password, "Accept the legacy login with username and password, 0 = device login only." );

	rs_cvars.admin_message = Cvar_Get( "rs_admin_message", "", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.admin_message, "Chat line sent to a player that enters the game." );
	rs_cvars.admin_message2 = Cvar_Get( "rs_admin_message2", "", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.admin_message2, "Second chat line sent to a player that enters the game." );
	rs_cvars.admin_message3 = Cvar_Get( "rs_admin_message3", "", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.admin_message3, "Third chat line sent to a player that enters the game." );

	// legacy rs_init.c: the server demo recorder is switched off with this
	// cvar, the name and the default are unchanged
	rs_cvars.noserverdemos = Cvar_Get( "rs_noserverdemos", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.noserverdemos, "Do not record server side demos of the players." );

	rs_cvars.demo_maxminutes = Cvar_Get( "rs_demo_maxminutes", "30", CVAR_ARCHIVE_ND );
	Cvar_CheckRange( rs_cvars.demo_maxminutes, "0", "1440", CV_INTEGER );
	Cvar_SetDescription( rs_cvars.demo_maxminutes, "Restart a server demo after this many minutes, 0 = never." );

	// one file handle per recording player, see RS_DEMO_MAX_RECORDERS
	rs_cvars.demo_maxrecorders = Cvar_Get( "rs_demo_maxrecorders", "40", CVAR_ARCHIVE_ND );
	Cvar_CheckRange( rs_cvars.demo_maxrecorders, "0", "64", CV_INTEGER );
	Cvar_SetDescription( rs_cvars.demo_maxrecorders, "Record at most this many server demos at the same time, one file handle each." );

	// The legacy proxy printed the map info of the new map from the
	// automapinfo module.  It only ran when the module was listed in
	// rs_modules, whose default is empty, so this is off by default.
	rs_cvars.automapinfo = Cvar_Get( "rs_automapinfo", "0", CVAR_ARCHIVE_ND );
	Cvar_SetDescription( rs_cvars.automapinfo, "Print the map info of the new map 20 seconds after a map change." );

	// the backend is fixed for the life of the process
	RS_DataSelectBackend( rs_cvars.data_backend->string );

#if !defined( _WIN32 )
	// a connection to a server that went away can raise SIGPIPE
	signal( SIGPIPE, SIG_IGN );
#endif

	RS_CommandsInit();
	RS_ClientsInit();
	RS_SecurityInit();
	RS_CheatLogInit();

	// no threads and no connection until the backend is usable
	if ( !RS_Enabled() ) {
		Com_Printf( "RecordSystem: inactive (rs_enable %i, %s backend)\n",
			rs_cvars.enable->integer, RS_DataBackendName() );
		return;
	}

	if ( !RS_DataInit() ) {
		Com_Printf( "^1RecordSystem: the %s backend failed to start, data features are disabled.^7\n",
			RS_DataBackendName() );
		return;
	}

	threads = rs_cvars.db_threads->integer;
	if ( threads < 1 ) {
		threads = 1;
	}
	if ( threads > 8 ) {
		threads = 8;
	}

	if ( !RS_JobsInit( threads ) ) {
		Com_Printf( "^1RecordSystem: worker thread pool failed to start, data features are disabled.^7\n" );
		return;
	}

	Com_Printf( "RecordSystem: initialized (%s backend, %i worker threads)\n",
		RS_DataBackendName(), RS_JobsThreadCount() );
}


/*
===============
RS_Shutdown

Called from the very top of SV_Shutdown so it also runs when the server is
torn down after a Com_Error drop.  This ends the current session only: the
worker threads stay alive and a new map can use them again.
===============
*/
void RS_Shutdown( void ) {
	if ( !rs_initialized ) {
		return;
	}

#if !defined( _WIN32 )
	if ( signalcaught ) {
		// crash handler context: no locks, the process is going away anyway
		return;
	}
#endif

	RS_DemoMapEnd();
	RS_ChallengeCancel();
	RS_JobsSessionReset();
	RS_ClientsReset();
	RS_LoginSessionReset();
	RS_SecurityShutdown();
}


/*
===============
RS_ProcessShutdown

Process exit, from Com_Shutdown: joins the worker threads and closes the
HTTP library.  Runs on the main thread, outside signal context.
===============
*/
void RS_ProcessShutdown( void ) {
	if ( !rs_initialized ) {
		return;
	}
	rs_initialized = qfalse;

	RS_CheatLogShutdown();
	RS_JobsShutdown();
	RS_DataShutdown();
}


void RS_MapEnd( void ) {
	RS_DemoMapEnd();
	// the players of the map that is left are gone, a challenge does not
	// survive the change
	RS_ChallengeCancel();
}


/*
===============
RS_MapStart

A map change keeps client_t, so the login state of a connected client has to
survive.  Only slots the engine has freed are cleared.
===============
*/
void RS_MapStart( void ) {
	int i;

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( i >= sv.maxclients || svs.clients == NULL || svs.clients[i].state == CS_FREE ) {
			RS_ClientInvalidate( i );
		}
	}

	// the mode watchdog compares against the mode the map was started with
	RS_SecurityMapStart();
	RS_DemoMapStart();
	// arms the automatic map info of the new map, printed by RS_MapInfoFrame
	RS_MapInfoMapStart();
	RS_DataMapStart();
}


void RS_MapRestart( void ) {
	RS_SecurityMapStart();
	// map_restart resets the game state in place and jumps sv.time by about
	// 400 ms, so the frames of a demo would no longer fit the gamestate the
	// file starts with
	RS_DemoMapEnd();
}


void RS_Frame( void ) {
	if ( !rs_initialized ) {
		return;
	}

	// a VM error inside GAME_CLIENT_COMMAND longjmps past RS_GameCommandEnd
	rs_game_command_active = qfalse;
	rs_game_command_depth = 0;

	// the demo recorder builds its snapshot from the game state of this frame
	RS_DemoFrame();

	// legacy RunFrame(): the login enforcement only runs in record mode (the
	// anticheat sits in the usercmd path and always runs)
	if ( rs_cvars.mode != NULL && rs_cvars.mode->integer == RS_MODE_RUN ) {
		RS_ForceLoginFrame();
	}
	RS_SecurityModeWatchdog();
	RS_MapInfoFrame();
	RS_ChallengeFrame();
	RS_LoginFrame();

	RS_DataFrame();
	// http backend: register-server, the first call, the heartbeat and the map change push
	RS_DataStatusFrame();
	RS_JobsFrame();
}


/*
===============
RS_GameCommandBegin / RS_GameCommandEnd

Bracket VM_Call( GAME_CLIENT_COMMAND ) in SV_ExecuteClientCommand.  The game
module echoes chat as "<name>^7: <text>" through G_PRINT while it handles the
command, so a player named "ClientTimerStop: ..." could otherwise forge a
record line.
===============
*/
void RS_GameCommandBegin( void ) {
	// a game command may run another one (trap_SendConsoleCommand( EXEC_NOW,
	// "rs_kill .." )), so the guard is nested instead of overwritten
	rs_game_command_depth++;
	rs_game_command_active = qtrue;
}


void RS_GameCommandEnd( void ) {
	if ( rs_game_command_depth > 0 ) {
		rs_game_command_depth--;
	}
	rs_game_command_active = ( rs_game_command_depth > 0 ) ? qtrue : qfalse;
}


/*
===============
RS_ClientThink

Runs in SV_ClientThink before cl->lastUsercmd is copied and the game is
called, so the game sees the corrected usercmd.  legacy FixCheats() and
StallPlayer() of rs_server_iface.c.
===============
*/
void RS_ClientThink( client_t *cl, usercmd_t *cmd ) {
	if ( rs_cvars.anticheat != NULL && rs_cvars.anticheat->integer ) {
		RS_FixCheatsOn( cl, cmd );
	}
	RS_StallPlayer( cl, cmd );
}


/*
===============
RS_GameClientCommand

Executes a client command for a client the way SV_ExecuteClientCommand does:
the text is tokenized for the game, then GAME_CLIENT_COMMAND runs.  The legacy
proxy faked this with VM_Exec() and the rcon tokenizer; rs_game_command_active
keeps a chat echo of that command from looking like a record line.
===============
*/
qboolean RS_GameClientCommand( int clientNum, const char *text ) {
	char line[MAX_STRING_CHARS];

	if ( sv.state != SS_GAME || svs.clients == NULL || gvm == NULL ) {
		return qfalse;
	}
	if ( clientNum < 0 || clientNum >= sv.maxclients ) {
		return qfalse;
	}

	Q_strncpyz( line, text, sizeof( line ) );
	Cmd_TokenizeString( line );

	RS_GameCommandBegin();
	VM_Call( gvm, 1, GAME_CLIENT_COMMAND, clientNum );
	RS_GameCommandEnd();

	return qtrue;
}


void RS_GameServerCommand( int clientNum, const char *text ) {
	(void)clientNum;

	// the defrag module answers the rcon "score" with the scores line of the
	// server status, the legacy proxy sniffed the same trap
	RS_ScoreCapture( text );
}

#endif // USE_RECORDSYSTEM && DEDICATED
