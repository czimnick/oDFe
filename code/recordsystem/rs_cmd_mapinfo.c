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
// rs_cmd_mapinfo.c -- ported "!mapinfo" module (modules/mapinfo/mapinfo.c)
// and the merged "automapinfo" module (modules/automapinfo/automapinfo.c)
//
// The legacy automapinfo was a 250 line copy of mapinfo that ran once per map
// change from a worker thread which slept 20 seconds and then read the current
// map and asked for its data.  It is one print function now, and the delay lives in
// the main thread frame loop (RS_MapInfoMapStart/RS_MapInfoFrame), so no worker
// ever sleeps and no worker ever touches the server state.
//
// Deviations from the legacy modules:
//  * the bitmask -> name decoding is the shared table of rs_cmdlib.c
//  * only the fields that are printed are requested (the legacy one fetched
//    the rating and file statistics as well)
//  * the current map and the map argument are lower cased and stripped of
//    control characters and of ' " \ % (RS_MapNameClean)
//  * the automatic print says exactly what !mapinfo says, so it has the
//    "Created:" line too (the legacy automapinfo did not print it); it
//    stays silent when the map is unknown or the API call fails, because there is
//    no client to answer and the legacy code passed a NULL name to the
//    "no results" chat line
//  * the automatic print is skipped when the map was already announced inside
//    RS_AUTOMAPINFO_MIN_INTERVAL_MS (the legacy thread started on every map,
//    mode and physic change)
//  * the legacy code ended with SV_SendServerCommand( ..., "\n" ), a server
//    command that is only a newline and that no client renders; it is dropped

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/mapinfo/mapinfo.c
#define RS_MAPINFO_LINE1		"print \"\n^3 Map Information for ^2%s ^7\n\""
#define RS_MAPINFO_HR			"print \"^5-----------------------------------------------------------------^7\n\""
#define RS_MAPINFO_NORESULTS	"chat  \"^7%s^2, sorry ^1NO^2 results found.^7\""
#define RS_MAPINFO_PLACE		"print \"^3 %-*s ^7%-*s ^3%-*s ^7\n\""

#define RS_MAPINFO_COL1			14
#define RS_MAPINFO_COL2			34
#define RS_MAPINFO_COL3			20
#define RS_MAPINFO_TEXT			512		// longname or author cell after escaping

// the legacy automapinfo worker waited for players to join the new map
#define RS_AUTOMAPINFO_DELAY_MS			20000
// and its module was reloaded on every map, mode and physic change; a server
// that cycles maps faster than that gets one announcement per interval
#define RS_AUTOMAPINFO_MIN_INTERVAL_MS	60000
// modules/automapinfo/automapinfo.c had this map ignored
#define RS_AUTOMAPINFO_SKIP_MAP			"test_bigbox"

typedef enum {
	RS_MAPINFO_OK = 0,
	RS_MAPINFO_NOTFOUND,
	RS_MAPINFO_FAILED
} rs_mapinfo_result_t;

typedef struct rs_mapinfo_s {
	char		map[RS_CMDLIB_MAPNAME];
	char		name[MAX_NAME_LENGTH];	// the asking client, for "no results"
	qboolean	toAll;					// legacy "show" or the automatic print
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_mapinfo_s;

// main thread state of the automatic print
static struct {
	qboolean	pending;
	int			due;		// Sys_Milliseconds of the queued print
	int			last;		// Sys_Milliseconds of the last queued print
	char		map[RS_CMDLIB_MAPNAME];
} rs_automapinfo;


/*
===============
RS_MapInfoFeatureRow

One "Weapons:"/"Items:"/"Functions:" row, skipped when the bitmask is 0 like
the legacy atoi() test.
===============
*/
static void RS_MapInfoFeatureRow( rs_reply_t *reply, const char *label, rs_feature_kind_t kind, int bits ) {
	char	names[RS_MAPINFO_TEXT];

	if ( bits == 0 ) {
		return;
	}
	if ( RS_FeatureNames( kind, bits, names, sizeof( names ) ) < 0 ) {
		return;
	}
	RS_ReplyPlayer( reply, RS_MAPINFO_PLACE, RS_MAPINFO_COL1, label, RS_MAPINFO_COL2, names, RS_MAPINFO_COL3, " " );
}


/*
===============
RS_MapInfoPrint

Worker thread.  The one print function of "!mapinfo" and of the automatic
print; it appends the complete block to the reply.
===============
*/
static rs_mapinfo_result_t RS_MapInfoPrint( rs_mapinfo_s *mi ) {
	rs_mapinfo_t	info;
	rs_err_t		err;
	char			cell1[RS_MAPINFO_TEXT];
	char			cell2[RS_MAPINFO_TEXT];
	char			cell3[RS_MAPINFO_TEXT];

	if ( !RS_DataMapInfo( mi->map, &info, &err ) ) {
		Q_strncpyz( mi->error, err.text, sizeof( mi->error ) );
		return RS_MAPINFO_FAILED;
	}

	// the legacy code sent the header before it looked at the row
	RS_ReplyPlayer( &mi->reply, RS_MAPINFO_LINE1, mi->map );
	RS_ReplyPlayer( &mi->reply, RS_MAPINFO_HR );

	if ( !info.found ) {
		if ( mi->name[0] != '\0' ) {
			char name[MAX_NAME_LENGTH];

			RS_ChatEscape( mi->name, name, sizeof( name ) );
			RS_ReplyPlayer( &mi->reply, RS_MAPINFO_NORESULTS, name );
		}
		return RS_MAPINFO_NOTFOUND;
	}

	RS_ChatEscape( info.name, cell1, sizeof( cell1 ) );
	RS_ChatEscape( info.longname, cell2, sizeof( cell2 ) );
	RS_ChatEscape( info.author, cell3, sizeof( cell3 ) );
	RS_ReplyPlayer( &mi->reply, RS_MAPINFO_PLACE, RS_MAPINFO_COL1, cell1, RS_MAPINFO_COL2, cell2, RS_MAPINFO_COL3, cell3 );

	RS_MapInfoFeatureRow( &mi->reply, "Weapons:", RS_FEATURE_WEAPONS, info.weapons );
	RS_MapInfoFeatureRow( &mi->reply, "Items:", RS_FEATURE_ITEMS, info.items );
	RS_MapInfoFeatureRow( &mi->reply, "Functions:", RS_FEATURE_FUNCS, info.funcs );

	if ( info.created[0] != '\0' ) {
		RS_ChatEscape( info.created, cell2, sizeof( cell2 ) );
		RS_ReplyPlayer( &mi->reply, RS_MAPINFO_PLACE, RS_MAPINFO_COL1, "Created:", RS_MAPINFO_COL2, cell2, RS_MAPINFO_COL3, " " );
	}

	return RS_MAPINFO_OK;
}


static void RS_MapInfoWork( rs_job_t *job ) {
	rs_mapinfo_s	*mi = (rs_mapinfo_s *)RS_JobData( job );

	RS_ReplyInit( &mi->reply, mi->toAll );

	if ( RS_MapInfoPrint( mi ) == RS_MAPINFO_FAILED ) {
		mi->failed = qtrue;
	}
}


static void RS_MapInfoDone( rs_job_t *job ) {
	rs_mapinfo_s	*mi = (rs_mapinfo_s *)RS_JobData( job );
	int				clientNum = RS_JobClientNum( job );
	client_t		*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( mi->failed ) {
		Com_Printf( "^1RecordSystem: !mapinfo query failed: %s^7\n", mi->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	// the completion of the automatic print has no client (clientNum < 0) and
	// its lines are all broadcast
	RS_ReplySend( &mi->reply, clientNum );
}


/*
===============
RS_MapInfoSubmit

Main thread: queue one print of "map".  name is the asking client for the "no
results" chat line, empty for the automatic print.
===============
*/
static qboolean RS_MapInfoSubmit( int clientNum, const char *map, const char *name, qboolean toAll ) {
	rs_mapinfo_s	*mi;
	rs_job_t		*job;

	mi = (rs_mapinfo_s *)calloc( 1, sizeof( *mi ) );
	if ( mi == NULL ) {
		return qfalse;
	}

	Q_strncpyz( mi->map, map, sizeof( mi->map ) );
	if ( name != NULL ) {
		Q_strncpyz( mi->name, name, sizeof( mi->name ) );
	}
	mi->toAll = toAll;

	job = RS_JobNew( clientNum, RS_MapInfoWork, RS_MapInfoDone );
	if ( job == NULL ) {
		free( mi );
		return qfalse;
	}
	RS_JobSetData( job, mi, NULL );

	if ( !RS_JobSubmit( job ) ) {
		return qfalse;
	}
	return qtrue;
}


/*
===============
RS_CmdMapInfo

!mapinfo [map] [show]
===============
*/
void RS_CmdMapInfo( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	char			map[RS_CMDLIB_MAPNAME];
	int				clientNum = RS_ClientNum( cl );
	int				argc;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	// the legacy loop overwrote the map with every argument that is not "show"
	if ( args.count > 0 ) {
		RS_MapNameClean( args.arg[args.count - 1], map, sizeof( map ) );
	} else {
		map[0] = '\0';
	}
	if ( map[0] == '\0' ) {
		RS_CurrentMapName( map, sizeof( map ) );
	}

	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	if ( !RS_MapInfoSubmit( clientNum, map, cl->name, args.show ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}


/*
===============
RS_MapInfoMapStart

RS_MapStart, main thread: arm the automatic map info of the new map.
===============
*/
void RS_MapInfoMapStart( void ) {
	char	map[RS_CMDLIB_MAPNAME];
	int		now;

	if ( rs_cvars.automapinfo == NULL || !rs_cvars.automapinfo->integer ) {
		return;
	}
	if ( !RS_Enabled() || RS_JobsThreadCount() == 0 ) {
		return;
	}

	RS_CurrentMapName( map, sizeof( map ) );
	if ( map[0] == '\0' || !Q_stricmp( map, RS_AUTOMAPINFO_SKIP_MAP ) ) {
		return;
	}

	now = Sys_Milliseconds();
	if ( rs_automapinfo.last != 0 && now - rs_automapinfo.last < RS_AUTOMAPINFO_MIN_INTERVAL_MS ) {
		return;
	}

	rs_automapinfo.last = now;
	rs_automapinfo.due = now + RS_AUTOMAPINFO_DELAY_MS;
	rs_automapinfo.pending = qtrue;
	Q_strncpyz( rs_automapinfo.map, map, sizeof( rs_automapinfo.map ) );
}


/*
===============
RS_MapInfoFrame

RS_Frame, main thread: the delay of the automatic map info, no worker sleeps.
===============
*/
void RS_MapInfoFrame( void ) {
	if ( !rs_automapinfo.pending ) {
		return;
	}
	if ( Sys_Milliseconds() - rs_automapinfo.due < 0 ) {
		return;
	}

	rs_automapinfo.pending = qfalse;
	RS_MapInfoSubmit( -1, rs_automapinfo.map, NULL, qtrue );
}

#endif // USE_RECORDSYSTEM && DEDICATED
