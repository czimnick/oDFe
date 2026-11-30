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
// rs_cmd_recent.c -- ported "!recent" module (modules/recent/recent.c)
//
// Deviations from the legacy module:
//  * a failed API call answers with the shared "can't reach the record service"
//    text
//  * the longname and the author are escaped for the "print" command, a quote
//    or a control character in them ended the server command
//  * a page behind the end of the list keeps the legacy behaviour: the header
//    and the rule, no entries

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/recent/recent.c
#define RS_RECENT_LINE1		"print \"^3 Recent Maps ^7\n\""
#define RS_RECENT_HR		"print \"^5-----------------------------------------------------------------^7\n\""
#define RS_RECENT_PLACE		"print \"^3%-*s ^7%-*s ^3%-*s ^7\n\""

#define RS_RECENT_ROWS		5		// legacy MAX_LIMIT_LENGTH
#define RS_RECENT_COL1		14
#define RS_RECENT_COL2		34
#define RS_RECENT_COL3		20
#define RS_RECENT_CELL		512

typedef struct rs_recent_s {
	int			startat;
	int			limit;
	qboolean	show;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_recent_s;


static void RS_RecentWork( rs_job_t *job ) {
	rs_recent_s		*recent = (rs_recent_s *)RS_JobData( job );
	rs_recentmap_t	maps[RS_RECENT_ROWS];
	rs_err_t		err;
	char			name[RS_RECENT_CELL];
	char			longname[RS_RECENT_CELL];
	char			author[RS_RECENT_CELL];
	int				count = 0;
	int				i;

	RS_ReplyInit( &recent->reply, recent->show );

	if ( !RS_DataRecentMaps( recent->startat, maps, &count, recent->limit, &err ) ) {
		recent->failed = qtrue;
		Q_strncpyz( recent->error, err.text, sizeof( recent->error ) );
		return;
	}

	RS_ReplyPlayer( &recent->reply, RS_RECENT_LINE1 );
	RS_ReplyPlayer( &recent->reply, RS_RECENT_HR );

	for ( i = 0; i < count; i++ ) {
		RS_ChatEscape( maps[i].name, name, sizeof( name ) );
		RS_ChatEscape( maps[i].longname, longname, sizeof( longname ) );
		RS_ChatEscape( maps[i].author, author, sizeof( author ) );

		RS_ReplyPlayer( &recent->reply, RS_RECENT_PLACE, RS_RECENT_COL1, name,
			RS_RECENT_COL2, longname, RS_RECENT_COL3, author );
	}
}


static void RS_RecentDone( rs_job_t *job ) {
	rs_recent_s	*recent = (rs_recent_s *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( recent->failed ) {
		Com_Printf( "^1RecordSystem: !recent query failed: %s^7\n", recent->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &recent->reply, clientNum );
}


/*
===============
RS_CmdRecent

!recent [show] [more] [1-5]
===============
*/
void RS_CmdRecent( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_recent_s		*recent;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, 0, -1, RS_RECENT_ROWS );
	RS_ParseCommonArgs( argv, argc, &args );

	recent = (rs_recent_s *)calloc( 1, sizeof( *recent ) );
	if ( recent == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	recent->show = args.show;
	recent->startat = args.startat;
	recent->limit = RS_RECENT_ROWS;

	for ( i = 0; i < args.count; i++ ) {
		int limit = atoi( args.arg[i] );

		// legacy: any positive number is the page size, everything above the
		// module limit is clamped to it
		if ( limit >= 1 ) {
			recent->limit = ( limit <= RS_RECENT_ROWS ) ? limit : RS_RECENT_ROWS;
		}
	}

	if ( recent->show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	job = RS_JobNew( clientNum, RS_RecentWork, RS_RecentDone );
	if ( job == NULL ) {
		free( recent );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, recent, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
