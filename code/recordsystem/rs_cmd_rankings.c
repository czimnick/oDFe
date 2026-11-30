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
// rs_cmd_rankings.c -- ported "!rankings" module (modules/rankings/rankings.c)
//
// The feed of the newest records, newest first, with the rank and the number of
// records of the ruleset of each record.
//
// Deviations from the legacy module:
//  * the rank and count of a row come from the shared functions of rs_data.h:
//    RS_DataRecordsFeed() fills the rank and the ruleset size of every row
//  * the ruleset is the shared one of rs_data.h: mode -1 and 0 are one "run"
//    ruleset
//  * a failed API call answers the shared "can't reach the record service" text
//  * the map argument is an exact map name, "_" and "%" are plain characters.
//    No map argument means every map.
//  * the header keeps the legacy blank ruleset ("^1 ") when no vq3/cpm word was
//    typed and every row shows its own ruleset in the physics column.
//  * the map word goes through RS_MapNameClean and every name is escaped.
//

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/rankings/rankings.c
#define RS_RANKINGS_LINE1			"print \"\n^3  mDd-Records recent rankings ^1%s^7\n\""
#define RS_RANKINGS_LINE2			"print \"^5-----------------------------------------------------------------^7\n\""
#define RS_RANKINGS_PLACE			"print \"^3%3s/%-3s ^7%-*s ^3%9s ^7%s ^7\n\""
#define RS_RANKINGS_PLACE_PHYSIC	"print \"^3%3s/%-3s ^7%-*s ^3%9s ^1%-5s ^7%s ^7\n\""

// legacy column width of the visname, widened by its colour codes
#define RS_RANKINGS_COL_NICK		20


typedef struct rs_rankings_s {
	char		map[RS_CMDLIB_ARG_LEN];
	int			physic;
	int			mode;
	int			startat;
	qboolean	ruleset;
	qboolean	toAll;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_rankings_s;


static void RS_RankingsWork( rs_job_t *job ) {
	rs_rankings_s		*rankings = (rs_rankings_s *)RS_JobData( job );
	rs_feedrow_t		rows[RS_DATA_RANK_ROWS];
	rs_err_t			err;
	char				physicString[RS_CMDLIB_PHYSIC_LEN];
	int					count = 0;
	int					i;

	RS_ReplyInit( &rankings->reply, rankings->toAll );

	if ( !RS_DataRecordsFeed( rankings->map, rankings->ruleset, rankings->physic, rankings->mode,
			rankings->startat, rows, &count, RS_DATA_RANK_ROWS, &err ) ) {
		rankings->failed = qtrue;
		Q_strncpyz( rankings->error, err.text, sizeof( rankings->error ) );
		return;
	}

	if ( rankings->ruleset ) {
		RS_PhysicModeString( rankings->physic, rankings->mode, physicString, sizeof( physicString ) );
	} else {
		Q_strncpyz( physicString, " ", sizeof( physicString ) );
	}

	RS_ReplyPlayer( &rankings->reply, RS_RANKINGS_LINE1, physicString );
	RS_ReplyPlayer( &rankings->reply, RS_RANKINGS_LINE2 );

	for ( i = 0; i < count; i++ ) {
		const rs_feedrow_t	*feed = &rows[i];
		int					colNick = RS_RANKINGS_COL_NICK;
		char				visname[RS_VISNAME_LEN];
		char				escapedMap[RS_DATA_MAP_LEN * 2 + 1];
		char				dftime[RS_CMDLIB_DFTIME_LEN];
		char				rankstr[16];
		char				countstr[16];
		char				recordPhysic[RS_CMDLIB_PHYSIC_LEN];

		RS_ChatEscape( feed->map, escapedMap, sizeof( escapedMap ) );
		RS_ChatEscape( feed->visname, visname, sizeof( visname ) );
		if ( (int)strlen( visname ) > (int)strlen( feed->strip_visname ) ) {
			colNick += (int)( strlen( visname ) - strlen( feed->strip_visname ) );
		}
		RS_MStimeToDFTime( feed->mstime, 0, dftime, sizeof( dftime ) );
		Com_sprintf( rankstr, sizeof( rankstr ), "%i", feed->dfrank );
		Com_sprintf( countstr, sizeof( countstr ), "%i", feed->count );

		if ( rankings->ruleset ) {
			RS_ReplyPlayer( &rankings->reply, RS_RANKINGS_PLACE,
				rankstr, countstr, colNick, visname, dftime, escapedMap );
		} else {
			RS_PhysicModeString( feed->physic, feed->mode, recordPhysic, sizeof( recordPhysic ) );
			RS_ReplyPlayer( &rankings->reply, RS_RANKINGS_PLACE_PHYSIC,
				rankstr, countstr, colNick, visname, dftime, recordPhysic, escapedMap );
		}
	}

	RS_ReplyPlayer( &rankings->reply, "print \"\n\"" );
}


static void RS_RankingsDone( rs_job_t *job ) {
	rs_rankings_s	*rankings = (rs_rankings_s *)RS_JobData( job );
	int				clientNum = RS_JobClientNum( job );
	client_t		*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );
	RS_HeavyCommandFinished( RS_HEAVY_RANKINGS );

	if ( rankings->failed ) {
		Com_Printf( "^1RecordSystem: !rankings query failed: %s^7\n", rankings->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &rankings->reply, clientNum );
}


/*
===============
RS_CmdRankings

!rankings [physic.mode] [show] [more] [map]
===============
*/
void RS_CmdRankings( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_rankings_s	*rankings;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, RS_CurrentPhysic(), RS_CurrentMode(), RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	rankings = (rs_rankings_s *)calloc( 1, sizeof( *rankings ) );
	if ( rankings == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	// the legacy loop kept the last word that was not a keyword
	if ( args.count > 0 ) {
		RS_MapNameClean( args.arg[args.count - 1], rankings->map, sizeof( rankings->map ) );
	}
	rankings->physic = args.physic;
	rankings->mode = args.mode;
	rankings->ruleset = args.ruleset;
	rankings->startat = args.startat;
	if ( rankings->startat > RS_CMDLIB_MAX_PAGE ) {
		rankings->startat = RS_CMDLIB_MAX_PAGE;
	}
	rankings->toAll = args.show;

	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	if ( !RS_HeavyCommandAllow( RS_HEAVY_RANKINGS ) ) {
		free( rankings );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_RankingsWork, RS_RankingsDone );
	if ( job == NULL ) {
		free( rankings );
		RS_HeavyCommandFinished( RS_HEAVY_RANKINGS );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, rankings, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_HeavyCommandFinished( RS_HEAVY_RANKINGS );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
