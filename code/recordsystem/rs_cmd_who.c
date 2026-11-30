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
// rs_cmd_who.c -- ported "!who" module (modules/who/who.c)
//
// Deviations from the legacy module:
//  * the result was used before the NULL check, a failed
//    lookup took the server down; here a failed
//    API call answers with the shared "can't reach the record service" text
//  * the two copies of the lookup ("all" and one server id) are one API call
//  * "startat" was copied into char substr[7] with strncpy(..., end), which
//    overflowed the stack for a long argument; the shared parser reads it

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/who/who.c
#define RS_WHO_LINE1	"print \"\n^3  Players Identified Online^7\n\""
#define RS_WHO_LINE2	"print \"^5-----------------------------------------------------^7\n\""
#define RS_WHO_PLACE	"print \" ^5%1s ^3(^7%4s^3)^7 %-*s ^3<- ^7%-s ^7\n\""
#define RS_WHO_NOENTRY	"chat \"^1-> ^7NO Results \""

#define RS_WHO_COL		14		// legacy MAX_COL_NICK_LENGTH

typedef struct rs_who_s {
	int			server_id;
	int			startat;
	qboolean	all;
	qboolean	show;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_who_s;


static void RS_WhoWork( rs_job_t *job ) {
	rs_who_s	*who = (rs_who_s *)RS_JobData( job );
	rs_whorow_t	rows[RS_DATA_WHO_ROWS];
	rs_err_t	err;
	char		visname[RS_VISNAME_LEN];
	char		colors[RS_VISNAME_LEN];
	char		serverId[16];
	char		userId[16];
	int			startat = who->startat;
	int			count = 0;
	int			i;

	RS_ReplyInit( &who->reply, who->show );

	// "all" is server id 0
	if ( !RS_DataWho( who->all ? 0 : who->server_id, startat, rows, &count, RS_CMDLIB_PAGE, &err ) ) {
		who->failed = qtrue;
		Q_strncpyz( who->error, err.text, sizeof( who->error ) );
		return;
	}

	// legacy: we are overpaged, so show the first page
	if ( RS_PagingClamp( startat, count ) != startat ) {
		if ( !RS_DataWho( who->all ? 0 : who->server_id, 0, rows, &count, RS_CMDLIB_PAGE, &err ) ) {
			who->failed = qtrue;
			Q_strncpyz( who->error, err.text, sizeof( who->error ) );
			return;
		}
	}

	RS_ReplyPlayer( &who->reply, RS_WHO_LINE1 );
	RS_ReplyPlayer( &who->reply, RS_WHO_LINE2 );

	for ( i = 0; i < count; i++ ) {
		int col = RS_WHO_COL;

		RS_ChatEscape( rows[i].visname, visname, sizeof( visname ) );
		RS_ChatEscape( rows[i].name_colors, colors, sizeof( colors ) );

		// legacy widened the column by the colour codes so "%-*s" lines up
		if ( strlen( visname ) > strlen( rows[i].strip_visname ) ) {
			col += (int)( strlen( visname ) - strlen( rows[i].strip_visname ) );
		}

		Com_sprintf( serverId, sizeof( serverId ), "%i", rows[i].server_id );
		Com_sprintf( userId, sizeof( userId ), "%i", rows[i].userid );
		RS_ReplyPlayer( &who->reply, RS_WHO_PLACE, serverId, userId, col, visname, colors );
	}

	if ( count == 0 ) {
		RS_ReplyPlayer( &who->reply, RS_WHO_NOENTRY );
	}
	RS_ReplyPlayer( &who->reply, "print \"\n\"" );
}


static void RS_WhoDone( rs_job_t *job ) {
	rs_who_s	*who = (rs_who_s *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( who->failed ) {
		Com_Printf( "^1RecordSystem: !who query failed: %s^7\n", who->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &who->reply, clientNum );
}


/*
===============
RS_CmdWho

!who [serverid] [startat##] [all] [show]
===============
*/
void RS_CmdWho( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_who_s		*who;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	who = (rs_who_s *)calloc( 1, sizeof( *who ) );
	if ( who == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	who->startat = args.startat;
	who->show = args.show;

	for ( i = 0; i < args.count; i++ ) {
		int server_id = atoi( args.arg[i] );

		if ( !Q_stricmpn( args.arg[i], "all", 3 ) ) {
			who->all = qtrue;
		} else if ( server_id >= 1 ) {
			who->server_id = server_id;
		}
	}

	if ( !who->all && who->server_id == 0 ) {
		who->server_id = RS_ServerId();
	}

	if ( who->show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	job = RS_JobNew( clientNum, RS_WhoWork, RS_WhoDone );
	if ( job == NULL ) {
		free( who );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, who, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
