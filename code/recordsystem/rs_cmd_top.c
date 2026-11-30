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
// rs_cmd_top.c -- ported "!top" module (modules/top/top.c)
//
// The page of a map/ruleset, in the three forms of the legacy module: the
// player list (default), the vq3+cpm list ("combined") and the country cup
// ("countries").  "loggedin" restricts the player list to the players that are
// on this server, "detail"/"date" add the country
// and the date of the record.
//
// Deviations from the legacy module:
//  * the player list is RS_DataTopList(), one API call that returns the rank of
//    the first row; the competition rank of the following rows is computed in
//    C.  The overpaged retry calls the same helper with startat 0.
//  * a failed API call answers the shared "can't reach the record service" text, so
//    an unreachable API does not look like an empty map ("NO Results").
//  * the ruleset is the shared one of rs_data.h: mode -1 and 0 are one "run"
//    ruleset, so a run time is ranked once.
//  * "combined" is the legacy "vq3+cpm summed time": per user the best time of
//    each physic in the ruleset, summed, ranked in C.  The sum has no single
//    defrag_version, so its record colour is "^3".
//  * "countries" is the country cup: per country the three best records of the
//    ruleset and the sum of their global ranks, lower is better, a country
//    needs three records.  Tied ranks are kept and a country whose top three
//    hold a tie is not dropped.  The cost is one pass over the records of the
//    ruleset, bounded by RS_TOP_COUNTRY_ROWS.
//  * the map word goes through RS_MapNameClean and every name is escaped for
//    the server command.
//  * "detail" and "date" are exact words now; a map called "detailmap" is a map.
//
// The legacy "!oldtop" list is dropped with the other old* modules; there is
// no command for it.
//

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/top/top.c
#define RS_TOP_LINE1				"print \"\n^3  Rankings on %s (^1%s^3)^7\n\""
#define RS_TOP_LINE2				"print \"^5-----------------------------------------------------^7\n\""
#define RS_TOP_LINE2_DETAIL			"print \"^5-----------------------------------------------------------------------------^7\n\""
#define RS_TOP_COUNTRY_FIRST_PLACE	"print \"^3 %3i.  ^7%s ^3%9i ^7\n\""
#define RS_TOP_COUNTRY_PLACE		"print \"^3 %3i.  ^7%s ^3%9i ^1%9s ^7\n\""
#define RS_TOP_NO_RESULTS			"print \"^1-> ^7NO Results \n\""
// "loggedin" without a server id listed every player (the
// legacy passed 0, which filters only when it is above 0)
#define RS_TOP_NO_SERVER_ID			"print \"^1-> ^7This server has no server id yet, the loggedin list is not available.\n\""

// legacy MAX_COL_NICK_LENGTH
#define RS_TOP_COL_NICK				22
// legacy MAX_LIMIT_LENGTH
#define RS_TOP_PAGE					RS_DATA_RANK_ROWS

typedef struct rs_top_s {
	char		map[RS_CMDLIB_ARG_LEN];
	int			physic;
	int			mode;
	int			startat;
	int			serverId;			// "loggedin", 0 = every player
	qboolean	detail;
	qboolean	combined;
	qboolean	countries;
	qboolean	loggedin;
	qboolean	toAll;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_top_s;


/*
===============
RS_TopUppercase

The legacy country rows upper cased the code in place; the result is copied into
a local buffer here, the data of the API answer is never written.
===============
*/
static void RS_TopUppercase( const char *in, char *out, int size ) {
	int i;

	if ( out == NULL || size <= 0 ) {
		return;
	}
	for ( i = 0; in != NULL && in[i] != '\0' && i < size - 1; i++ ) {
		char c = in[i];

		out[i] = ( c >= 'a' && c <= 'z' ) ? (char)( c - 'a' + 'A' ) : c;
	}
	out[i] = '\0';
}


static void RS_TopFail( rs_top_s *top, const char *error ) {
	top->failed = qtrue;
	Q_strncpyz( top->error, error != NULL ? error : "", sizeof( top->error ) );
}


static void RS_TopHeader( rs_top_s *top, const char *physic ) {
	char		map[RS_CMDLIB_ARG_LEN * 2 + 1];

	RS_ChatEscape( top->map, map, sizeof( map ) );
	RS_ReplyPlayer( &top->reply, RS_TOP_LINE1, map, physic );
	RS_ReplyPlayer( &top->reply, top->detail ? RS_TOP_LINE2_DETAIL : RS_TOP_LINE2 );
}


static void RS_TopNoResults( rs_top_s *top ) {
	RS_ReplyPlayer( &top->reply, RS_TOP_NO_RESULTS );
	RS_ReplyPlayer( &top->reply, "print \"\n\"" );
}


/*
===============
RS_TopFormatRow

One player/combined row.  colNick is the legacy 22 widened by the colour codes
of the visname, so "%-*s" lines the columns up.
===============
*/
static void RS_TopFormatRow( rs_top_s *top, const char *visname, const char *strip,
	const char *country, const char *recColor, int mstime, int record,
	int timestamp, int position ) {
	char		line[512];
	char		escaped[RS_VISNAME_LEN];
	char		countrystr[16];
	char		datestr[32];
	char		dftime[RS_CMDLIB_DFTIME_LEN];
	char		dif[RS_CMDLIB_DFTIME_LEN];
	int			colNick = RS_TOP_COL_NICK;
	qboolean	firstPlace;

	RS_ChatEscape( RS_NullStr( visname ), escaped, sizeof( escaped ) );
	if ( (int)strlen( escaped ) > (int)strlen( RS_NullStr( strip ) ) ) {
		colNick += (int)( strlen( escaped ) - strlen( RS_NullStr( strip ) ) );
	}

	RS_MStimeToDFTime( mstime, 0, dftime, sizeof( dftime ) );
	RS_DiffString( mstime, record, 2, dif, sizeof( dif ) );

	countrystr[0] = '\0';
	datestr[0] = '\0';
	if ( top->detail ) {
		if ( RS_NullStr( country )[0] != '\0' ) {
			char	code[16];

			RS_TopUppercase( country, code, sizeof( code ) );
			RS_ChatEscape( code, countrystr, sizeof( countrystr ) - 2 );
			Q_strcat( countrystr, sizeof( countrystr ), "  " );
		}
		RS_DateString( timestamp, datestr, sizeof( datestr ) );
	}

	firstPlace = ( mstime == record ) ? qtrue : qfalse;
	if ( RS_TopRowText( line, sizeof( line ), position, countrystr, colNick, escaped,
		recColor, dftime, dif, datestr, firstPlace ) >= 0 ) {
		RS_ReplyPlayer( &top->reply, "%s", line );
	}
}


/*
===============
RS_TopPlayers

The default list.  RS_DataTopList() gives the ordered page (its "loggedin"
subset keeps the global ranks); the ruleset record is one RS_DataRankStats().
===============
*/
static qboolean RS_TopPlayers( rs_top_s *top ) {
	rs_ranklist_s	list;
	rs_err_t		err;
	char			physic[RS_CMDLIB_PHYSIC_LEN];
	int				startat = top->startat;
	int				count = 0;
	int				record = 0;
	int				i;
	qboolean		ok;

	if ( top->loggedin && top->serverId <= 0 ) {
		RS_ReplyPlayer( &top->reply, RS_TOP_NO_SERVER_ID );
		return qtrue;
	}

	for ( ;; ) {
		ok = RS_DataTopList( top->map, top->physic, top->mode, top->loggedin ? top->serverId : 0,
			startat, RS_TOP_PAGE, &list, &err );
		if ( !ok ) {
			RS_TopFail( top, err.text );
			return qfalse;
		}
		// legacy: we are overpaged, so show the first page
		if ( startat > 0 && list.count == 0 ) {
			startat = 0;
			continue;
		}
		break;
	}

	if ( !RS_DataRankStats( top->map, top->physic, top->mode, &count, &record, &err ) ) {
		RS_TopFail( top, err.text );
		return qfalse;
	}
	(void)count;

	RS_PhysicModeString( top->physic, top->mode, physic, sizeof( physic ) );
	RS_TopHeader( top, physic );

	for ( i = 0; i < list.count; i++ ) {
		const rs_rankrow_t *row = &list.row[i];

		RS_TopFormatRow( top, row->visname, row->strip_visname, row->country,
			row->defrag_version >= 19112 ? "^3" : "^7", row->mstime, record,
			row->timestamp, startat + i + 1 );
	}

	if ( list.count == 0 ) {
		RS_TopNoResults( top );
	} else {
		RS_ReplyPlayer( &top->reply, "print \"\n\"" );
	}

	return qtrue;
}


/*
===============
RS_TopCombined

"vq3+cpm": per user the best time of each physic in the ruleset, summed, sorted
by the sum (RS_DataTopCombined).  The data layer ranks the rows of the page
globally.
===============
*/
static qboolean RS_TopCombined( rs_top_s *top ) {
	rs_topcombined_t	combined;
	rs_err_t			err;
	char				physic[RS_CMDLIB_PHYSIC_LEN];
	int					startat = top->startat;
	int					i;

	if ( top->mode > 0 ) {
		Com_sprintf( physic, sizeof( physic ), "vq3+cpm.%i", top->mode );
	} else {
		Q_strncpyz( physic, "vq3+cpm", sizeof( physic ) );
	}

	for ( ;; ) {
		if ( !RS_DataTopCombined( top->map, top->mode, startat, &combined, &err ) ) {
			RS_TopFail( top, err.text );
			return qfalse;
		}
		if ( startat > 0 && combined.count == 0 ) {
			// we are overpaged, so show the first page
			startat = 0;
			continue;
		}
		break;
	}

	RS_TopHeader( top, physic );

	if ( combined.count == 0 ) {
		RS_TopNoResults( top );
		return qtrue;
	}

	for ( i = 0; i < combined.count; i++ ) {
		const rs_topcombined_row_t *row = &combined.row[i];

		RS_TopFormatRow( top, row->visname, row->strip_visname, row->country,
			"^3", row->total, combined.record, row->timestamp, startat + i + 1 );
	}

	RS_ReplyPlayer( &top->reply, "print \"\n\"" );
	return qtrue;
}


static int RS_TopCountryCompare( const void *a, const void *b ) {
	const rs_countrycup_entry_t	*ca = (const rs_countrycup_entry_t *)a;
	const rs_countrycup_entry_t	*cb = (const rs_countrycup_entry_t *)b;
	int						sa;
	int						sb;

	sa = ca->rank[0] + ca->rank[1] + ca->rank[2];
	sb = cb->rank[0] + cb->rank[1] + cb->rank[2];
	if ( sa != sb ) {
		return ( sa < sb ) ? -1 : 1;
	}
	return Q_stricmp( ca->code, cb->code );
}


/*
===============
RS_TopCountries

The country cup (RS_DataCountryCup): the data layer returns every country with
three records and the global ranks of its three best ones; a country's score is
the sum of those ranks (lower is better).
===============
*/
static qboolean RS_TopCountries( rs_top_s *top ) {
	rs_countrycup_t			cup;
	rs_err_t				err;
	char					physic[RS_CMDLIB_PHYSIC_LEN];
	rs_countrycup_entry_t	*page = cup.entry;
	int						candidateCount;
	int						startat = top->startat;
	int						pageCount = 0;
	int						pageScore = 0;
	int						i;

	if ( !RS_DataCountryCup( top->map, top->physic, top->mode, &cup, &err ) ) {
		RS_TopFail( top, err.text );
		return qfalse;
	}
	candidateCount = cup.count;

	if ( startat < 0 ) {
		startat = 0;
	}
	if ( startat > RS_CMDLIB_MAX_PAGE ) {
		startat = RS_CMDLIB_MAX_PAGE;
	}

	qsort( page, candidateCount, sizeof( page[0] ), RS_TopCountryCompare );

	RS_PhysicModeString( top->physic, top->mode, physic, sizeof( physic ) );
	RS_TopHeader( top, physic );

	if ( candidateCount == 0 ) {
		RS_TopNoResults( top );
		return qtrue;
	}
	if ( startat >= candidateCount ) {
		// we are overpaged, so show the first page
		startat = 0;
	}

	pageScore = page[startat].rank[0] + page[startat].rank[1] + page[startat].rank[2];
	for ( i = startat; i < candidateCount && pageCount < RS_TOP_PAGE; i++ ) {
		int			score = page[i].rank[0] + page[i].rank[1] + page[i].rank[2];
		char		code[32];

		RS_ChatEscape( page[i].code, code, sizeof( code ) );
		if ( score == pageScore ) {
			RS_ReplyPlayer( &top->reply, RS_TOP_COUNTRY_FIRST_PLACE, i + 1, code, score );
		} else {
			char diff[16];

			Com_sprintf( diff, sizeof( diff ), "+%i", score - pageScore );
			RS_ReplyPlayer( &top->reply, RS_TOP_COUNTRY_PLACE, i + 1, code, score, diff );
		}
		pageCount++;
	}

	RS_ReplyPlayer( &top->reply, "print \"\n\"" );
	return qtrue;
}


static void RS_TopWork( rs_job_t *job ) {
	rs_top_s	*top = (rs_top_s *)RS_JobData( job );

	RS_ReplyInit( &top->reply, top->toAll );

	if ( top->countries ) {
		RS_TopCountries( top );
	} else if ( top->combined ) {
		RS_TopCombined( top );
	} else {
		RS_TopPlayers( top );
	}
}


// the two lists that read the whole ruleset of a map; the player list is paged
// by RS_DataTopList and needs no guard
static rs_heavycmd_t RS_TopHeavyClass( const rs_top_s *top ) {
	if ( top->countries ) {
		return RS_HEAVY_TOP_COUNTRIES;
	}
	if ( top->combined ) {
		return RS_HEAVY_TOP_COMBINED;
	}
	return RS_HEAVY_NONE;
}


static void RS_TopDone( rs_job_t *job ) {
	rs_top_s	*top = (rs_top_s *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );
	RS_HeavyCommandFinished( RS_TopHeavyClass( top ) );

	if ( top->failed ) {
		Com_Printf( "^1RecordSystem: !top query failed: %s^7\n", top->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &top->reply, clientNum );
}


/*
===============
RS_CmdTop

!top [map] [physic.mode] [startat##] [detail] [combined] [countries] [show]
     [more] [mode#|mode.#] [loggedin] [date]
===============
*/
void RS_CmdTop( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_top_s		*top;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;
	rs_heavycmd_t	heavy;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, RS_CurrentPhysic(), RS_CurrentMode(), RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	top = (rs_top_s *)calloc( 1, sizeof( *top ) );
	if ( top == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	for ( i = 0; i < args.count; i++ ) {
		const char *word = args.arg[i];

		if ( !Q_stricmp( word, "detail" ) || !Q_stricmp( word, "date" ) ) {
			top->detail = qtrue;
		} else if ( !Q_stricmp( word, "combined" ) ) {
			top->combined = qtrue;
		} else if ( !Q_stricmp( word, "countries" ) || !Q_stricmp( word, "country" ) ) {
			top->countries = qtrue;
		} else if ( !Q_stricmp( word, "loggedin" ) ) {
			top->loggedin = qtrue;
		} else if ( !Q_stricmp( word, "mode" ) || !Q_stricmpn( word, "mode.", 5 ) ) {
			// the ruleset parser read it; only a bare or "mode." word is one,
			// a map called "modern..." is a map
		} else {
			RS_MapNameClean( word, top->map, sizeof( top->map ) );
		}
	}

	if ( top->map[0] == '\0' ) {
		RS_CurrentMapName( top->map, sizeof( top->map ) );
	}

	top->physic = args.physic;
	top->mode = args.mode;
	top->startat = args.startat;
	if ( top->startat > RS_CMDLIB_MAX_PAGE ) {
		top->startat = RS_CMDLIB_MAX_PAGE;
	}
	top->serverId = RS_ServerId();
	top->toAll = args.show;

	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	heavy = RS_TopHeavyClass( top );
	if ( !RS_HeavyCommandAllow( heavy ) ) {
		free( top );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_TopWork, RS_TopDone );
	if ( job == NULL ) {
		free( top );
		RS_HeavyCommandFinished( heavy );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, top, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_HeavyCommandFinished( heavy );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
