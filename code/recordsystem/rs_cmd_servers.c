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
// rs_cmd_servers.c -- ported "!servers" module (modules/servers/servers.c)
//
// Deviations from the legacy module:
//  * a failed API call answers with the shared "can't reach the record service"
//    text
//  * the footer of the player list of one server uses the last entry returned
//  * the data layer returns at most RS_DATA_SERVERS_MAX servers (and
//    RS_DATA_SERVER_PLAYERS_MAX players of one server), the reply buffer
//    bounds the rest
//  * the speed award name and the player nick are compared case insensitively
//    (legacy strcmp), the spelling in the API answer is not case stable

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/servers/servers.c
#define RS_SERVERS_LINE1	"print \"\n^3  mDd Serverlist ^7\n\""
#define RS_SERVERS_HEADER	"print \"\n  ^7%-s ^7%-s ^7(^3%i^7) ^1%-s^7\n\""
#define RS_SERVERS_LINE2	"print \"^5---------------------------------------------------------------------------^7\n\""
#define RS_SERVERS_PLACE	"print \"^5%2i ^3(%i) ^7%-12s ^7%-*s ^1%-s^7\n\""
#define RS_SERVERS_PLAYERS	"print \"^5%-7s ^7%-7s ^2%1s ^7%-*s ^1%10s^7\n\""
#define RS_SERVERS_SPEEDAWARD	"print \"^5 Speed Award       ^7%-16s^7: %2i ups ^7\n\""

#define RS_SERVERS_COL		30		// legacy MAX_COLS_LENGTH

typedef struct rs_servers_s {
	int			server_id;
	qboolean	show;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
	// the worker fills one of them, they are large and live with the job
	rs_serverstatus_t	status;
	rs_serverlist_t		list;
} rs_servers_s;


static int RS_ServersColorWidth( const char *name ) {
	int width = RS_SERVERS_COL;
	int i;

	for ( i = 0; name[i] != '\0'; i++ ) {
		if ( name[i] == '^' && name[i + 1] >= '0' && name[i + 1] <= '9' ) {
			width += 2;
		}
	}
	return width;
}


/*
===============
RS_ServersOne

The list of one server: header, one line per player, speed award footer.
qfalse when the server has no status row.
===============
*/
static qboolean RS_ServersOne( rs_servers_s *srv ) {
	rs_err_t	err;
	rs_serverstatus_t *status = &srv->status;
	char		name[RS_VISNAME_LEN];
	char		map[RS_DATA_MAP_LEN];
	char		ipport[RS_DATA_ADDRESS_LEN];
	int			i;

	if ( !RS_DataServerStatus( srv->server_id, status, &err ) ) {
		srv->failed = qtrue;
		Q_strncpyz( srv->error, err.text, sizeof( srv->error ) );
		return qfalse;
	}
	if ( !status->found ) {
		return qfalse;
	}

	RS_ChatEscape( status->name, name, sizeof( name ) );
	RS_ChatEscape( status->map, map, sizeof( map ) );
	RS_ChatEscape( status->address, ipport, sizeof( ipport ) );
	RS_ReplyPlayer( &srv->reply, RS_SERVERS_HEADER, name, map, status->curPlayers, ipport );
	RS_ReplyPlayer( &srv->reply, RS_SERVERS_LINE2 );

	for ( i = 0; i < status->playerCount; i++ ) {
		const rs_serverplayer_t	*player = &status->player[i];
		char					dftime[RS_CMDLIB_DFTIME_LEN];
		char					colors[RS_VISNAME_LEN];

		RS_ChatEscape( player->name, colors, sizeof( colors ) );

		RS_MStimeToDFTime( player->mstime, 0, dftime, sizeof( dftime ) );
		// "(speed)" when the player holds the speed award, "(spec)" when a
		// player is watched, "*" when the player is logged in
		RS_ReplyPlayer( &srv->reply, RS_SERVERS_PLAYERS,
			!Q_stricmp( status->speedAwardName, player->name ) ? "(speed)" : "",
			player->spectator ? "(spec)" : "",
			player->loggedIn ? "*" : "",
			RS_ServersColorWidth( colors ), colors, dftime );
	}

	RS_ReplyPlayer( &srv->reply, RS_SERVERS_LINE2 );
	if ( status->speedAward > 0 ) {
		char speedname[64];

		RS_ChatEscape( status->speedAwardName, speedname, sizeof( speedname ) );
		RS_ReplyPlayer( &srv->reply, RS_SERVERS_SPEEDAWARD, speedname, status->speedAward );
	}
	return qtrue;
}


/*
===============
RS_ServersAll

The whole server list.
===============
*/
static void RS_ServersAll( rs_servers_s *srv ) {
	rs_err_t	err;
	char		name[RS_VISNAME_LEN];
	char		map[RS_DATA_MAP_LEN];
	char		ipport[RS_DATA_ADDRESS_LEN];
	int			i;

	if ( !RS_DataServerList( &srv->list, &err ) ) {
		srv->failed = qtrue;
		Q_strncpyz( srv->error, err.text, sizeof( srv->error ) );
		return;
	}

	if ( srv->list.count > 0 ) {
		RS_ReplyPlayer( &srv->reply, RS_SERVERS_LINE1 );
		RS_ReplyPlayer( &srv->reply, RS_SERVERS_LINE2 );

		for ( i = 0; i < srv->list.count; i++ ) {
			const rs_serverrow_t *server = &srv->list.row[i];

			RS_ChatEscape( server->name, name, sizeof( name ) );
			RS_ChatEscape( server->map, map, sizeof( map ) );
			RS_ChatEscape( server->address, ipport, sizeof( ipport ) );

			RS_ReplyPlayer( &srv->reply, RS_SERVERS_PLACE, server->server_id,
				server->players, map, RS_ServersColorWidth( name ), name, ipport );
		}
	}
}


static void RS_ServersWork( rs_job_t *job ) {
	rs_servers_s	*srv = (rs_servers_s *)RS_JobData( job );

	RS_ReplyInit( &srv->reply, srv->show );

	if ( srv->server_id > 0 ) {
		// a server id without a status row falls back to the whole list
		if ( !RS_ServersOne( srv ) ) {
			if ( srv->failed ) {
				return;
			}
			srv->server_id = 0;
		}
	}

	if ( srv->server_id == 0 ) {
		RS_ServersAll( srv );
		if ( srv->failed ) {
			return;
		}
	}

	RS_ReplyPlayer( &srv->reply, "print \"\n\"" );
}


static void RS_ServersDone( rs_job_t *job ) {
	rs_servers_s	*srv = (rs_servers_s *)RS_JobData( job );
	int				clientNum = RS_JobClientNum( job );
	client_t		*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( srv->failed ) {
		Com_Printf( "^1RecordSystem: !servers query failed: %s^7\n", srv->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &srv->reply, clientNum );
}


/*
===============
RS_CmdServers

!servers [id] [show]
===============
*/
void RS_CmdServers( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_servers_s	*srv;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	srv = (rs_servers_s *)calloc( 1, sizeof( *srv ) );
	if ( srv == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	srv->show = args.show;
	for ( i = 0; i < args.count; i++ ) {
		int server_id = atoi( args.arg[i] );

		if ( server_id >= 1 ) {
			srv->server_id = server_id;
		}
	}

	if ( srv->show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	job = RS_JobNew( clientNum, RS_ServersWork, RS_ServersDone );
	if ( job == NULL ) {
		free( srv );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, srv, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
