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
// rs_http_status.c -- the engine side of the HTTP backend: the configuration
// from the cvars, the status snapshot of the server and the heartbeat
// scheduler on the main thread (the session itself is rs_http.c)
//
// The main thread never calls the API server.  Every 30 to 60 seconds (the range
// the API server sends, plus the random jitter of the session), on the first frame
// of a map and when the session asks for it, it copies the status of the server
// into an immutable snapshot and queues a job; the job (a worker thread) sends it
// with RS_HttpRegister().

#include "rs_local.h"
#include "rs_http.h"

#include <stdlib.h>
#include <string.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// RS_BuildOSPath adds fs_game: <fs_homepath>/defrag/rs_server.key on a defrag server
#define RS_HTTP_KEY_QPATH		"rs_server.key"
// when the job pool refuses a heartbeat: ask again after this long
#define RS_HTTP_STATUS_RETRY_MS	5000

static qboolean	rs_status_active;
static qboolean	rs_status_inflight;
static int		rs_status_retry_at;

typedef struct rs_status_job_s {
	rs_http_trigger_t	trigger;
} rs_status_job_t;


/*
===============
RS_HttpStatusSetup

Main thread, RS_Init: builds the configuration from the cvars and starts the
session (key file, fingerprint on the console).  The key file lives next to the
other files the server writes: <fs_homepath>/<fs_game>/rs_server.key, i.e.
<fs_homepath>/defrag/rs_server.key.
===============
*/
qboolean RS_HttpStatusSetup( void ) {
	rs_http_config_t	cfg;
	char				path[512];

	memset( &cfg, 0, sizeof( cfg ) );
	Q_strncpyz( cfg.url, rs_cvars.api_url->string, sizeof( cfg.url ) );
	Q_strncpyz( cfg.caFile, rs_cvars.api_ca->string, sizeof( cfg.caFile ) );
	Q_strncpyz( cfg.odfeVersion, Q3_VERSION, sizeof( cfg.odfeVersion ) );

	RS_BuildOSPath( path, sizeof( path ), "fs_homepath", RS_HTTP_KEY_QPATH );
	Q_strncpyz( cfg.keyFile, path, sizeof( cfg.keyFile ) );
	FS_CreatePath( path );

	if ( !RS_HttpCurlGlobalInit() ) {
		Com_Printf( "^1RecordSystem: libcurl failed to start^7\n" );
		return qfalse;
	}
	if ( !RS_HttpInit( &cfg, RS_HttpCurlTransport ) ) {
		RS_HttpCurlGlobalCleanup();
		return qfalse;
	}
	rs_status_active = qtrue;
	return qtrue;
}


void RS_HttpStatusShutdown( void ) {
	if ( !rs_status_active ) {
		return;
	}
	rs_status_active = qfalse;
	RS_HttpShutdown();
	RS_HttpCurlGlobalCleanup();
}


/*
===============
RS_HttpStatusSnapshot

The state of the server as the status heartbeat of the API needs it (what the legacy
rcon poller collected): host name, map, ruleset, players.  The values of a player
are the ones of the "score" xml: the name with colours, the bare ip, the ping.
===============
*/
static void RS_HttpStatusSnapshot( rs_http_snapshot_t *snap ) {
	int		i;
	int		mode;

	memset( snap, 0, sizeof( *snap ) );
	Q_strncpyz( snap->name, Cvar_VariableString( "sv_hostname" ), sizeof( snap->name ) );
	snap->port = Cvar_VariableIntegerValue( "net_port" );
	Q_strncpyz( snap->map, Cvar_VariableString( "mapname" ), sizeof( snap->map ) );
	snap->physic = Cvar_VariableIntegerValue( "df_promode" ) ? 1 : 0;
	mode = Cvar_VariableIntegerValue( "defrag_mode" );
	snap->mode = ( mode > 0 && mode <= 7 ) ? mode : 0;
	snap->maxPlayers = sv_maxclients != NULL ? sv_maxclients->integer : 0;
	Q_strncpyz( snap->odfeVersion, Q3_VERSION, sizeof( snap->odfeVersion ) );
	Com_sprintf( snap->gameVersion, sizeof( snap->gameVersion ), "%i", Cvar_VariableIntegerValue( "defrag_vers" ) );

	if ( svs.clients == NULL ) {
		return;
	}
	for ( i = 0; i < sv.maxclients && snap->playerCount < RS_HTTP_PLAYERS_MAX; i++ ) {
		const client_t		*cl = svs.clients + i;
		const rs_client_t	*rscl;
		rs_http_player_t	*player;

		if ( cl->state < CS_CONNECTED ) {
			continue;
		}
		rscl = RS_Client( i );
		player = &snap->player[snap->playerCount++];
		player->slot = i;
		Q_strncpyz( player->name, cl->name, sizeof( player->name ) );
		player->uid = rscl != NULL ? rscl->userid : 0;
		// the bare host (the stock userinfo ip carries the port); the API server
		// only uses it for the country and does not store it
		Q_strncpyz( player->ip, Info_ValueForKey( cl->userinfo, "ip" ), sizeof( player->ip ) );
		player->ping = cl->ping;
		if ( rscl != NULL && RS_ClientIsSpectator( i ) ) {
			// whom the spectator watches is not tracked by the record system
			player->spectating[0] = '\0';
		}
	}
}


static void RS_HttpStatusWork( rs_job_t *job ) {
	rs_status_job_t	*data = (rs_status_job_t *)RS_JobData( job );
	rs_err_t		err;

	// the outcome is in the session state (rs_status), the errors are logged
	// there once per change
	( void )RS_HttpRegister( data->trigger, &err );
}


static void RS_HttpStatusDone( rs_job_t *job ) {
	( void )job;
	rs_status_inflight = qfalse;
}


/*
===============
RS_HttpStatusFrame

Main thread, every frame (RS_Frame): starts the register call when it is due.
One call is in flight at a time.
===============
*/
void RS_HttpStatusFrame( void ) {
	rs_http_snapshot_t	*snap;
	rs_status_job_t		*data;
	rs_job_t			*job;
	int					now;

	if ( !rs_status_active || rs_status_inflight || sv.state != SS_GAME || !RS_HttpDue() ) {
		return;
	}
	now = Sys_Milliseconds();
	if ( (int)( (unsigned)now - (unsigned)rs_status_retry_at ) < 0 ) {
		return;
	}

	snap = (rs_http_snapshot_t *)malloc( sizeof( *snap ) );
	data = (rs_status_job_t *)calloc( 1, sizeof( *data ) );
	if ( snap == NULL || data == NULL ) {
		free( snap );
		free( data );
		rs_status_retry_at = now + RS_HTTP_STATUS_RETRY_MS;
		return;
	}
	RS_HttpStatusSnapshot( snap );
	RS_HttpSetSnapshot( snap );
	free( snap );
	data->trigger = RS_HttpTakeTrigger();

	job = RS_JobNew( -1, RS_HttpStatusWork, RS_HttpStatusDone );
	if ( job == NULL ) {
		free( data );
		rs_status_retry_at = now + RS_HTTP_STATUS_RETRY_MS;
		return;
	}
	RS_JobKeepAcrossSessions( job );
	RS_JobSetData( job, data, NULL );
	if ( !RS_JobSubmit( job ) ) {
		// the job and its data are freed, the trigger is asked for again
		rs_status_retry_at = now + RS_HTTP_STATUS_RETRY_MS;
		return;
	}
	rs_status_inflight = qtrue;
}


// RS_MapStart: the new map is pushed at once (at most once per 5 s)
void RS_HttpStatusMapStart( void ) {
	if ( rs_status_active ) {
		RS_HttpMapChanged();
	}
}


/*
===============
RS_HttpStatusPrint

The http lines of rs_status.
===============
*/
void RS_HttpStatusPrint( void ) {
	rs_http_info_t	info;

	RS_HttpGetInfo( &info );
	Com_Printf( "  backend   : http (%s)\n", info.url );
	Com_Printf( "  http      : %s", RS_HttpStateName( info.state ) );
	if ( info.state == RS_HTTP_STATE_APPROVED ) {
		Com_Printf( " as server %i, token age %i s, valid for %i s", info.serverId, info.tokenAgeSeconds, info.tokenValidSeconds );
	} else if ( info.state == RS_HTTP_STATE_DENIED && info.denyCode[0] != '\0' ) {
		Com_Printf( " (%s)", info.denyCode );
	}
	Com_Printf( "\n" );
	Com_Printf( "  key       : fingerprint %s, next register call %s\n", info.fingerprint,
		info.nextDueSeconds > 0 ? va( "in %i s", info.nextDueSeconds ) : "due" );
	Com_Printf( "  api calls : %i, %i failed, %i register calls (%i after a 401), %i failures in a row\n",
		info.calls, info.callErrors, info.registers, info.reregisters, info.failures );
	if ( info.lastError[0] != '\0' ) {
		Com_Printf( "  last error: %s\n", info.lastError );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
