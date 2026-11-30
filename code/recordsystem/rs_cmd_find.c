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
// rs_cmd_find.c -- ported "!find" module (modules/find/find.c)
//
// Deviations from the legacy module:
//  * "page##" is read with atoi() into an int, not copied into a small buffer
//  * the grid of 3 entries per line is flushed through the bounded reply
//    buffer, so long map names cannot overflow it
//  * every row of 3 entries and the last partial row end with a newline
//  * one API call returns the page and the total number of matches; a search
//    term is passed as plain text, so "%" or "_" search for those characters
//  * a map term that is no feature filter and no keyword is escaped for the
//    chat line
//  * the "random" option asks the API for a random selection of the filter
//  * a failed API call answers with the shared "can't reach the record service"
//    text

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/find/find.c
#define RS_FIND_USAGE			"print \"^1-> ^2Usage: !find <map>|<+features>|<-features> [random] [page#] [help] [show]^7\n\""
#define RS_FIND_SINGLE			"print \"^1-> ^3Found ^7%i ^3map matching '^7%s^3'^7: %s\n\""
#define RS_FIND_MULTIPLE		"print \"^1-> ^3Found ^7%i ^3maps matching '^7%s^3'^7:\n\""
#define RS_FIND_PLACE			"print \"^1-> ^3%s ^7%s \n\""
#define RS_FIND_NORESULTS		"print \"^1-> ^7NO Results \n\""
#define RS_FIND_MORE			"print \" ...\n\""
#define RS_FIND_ENTRY_COLOR1	"^5%s^3(^1%s^3) "
#define RS_FIND_ENTRY_COLOR2	"^3%s^3(^1%s^3) "
#define RS_FIND_USAGE_DETAILED	"print \"^1-> ^2Usage: ^5!find <map>|<+features>|<-features> [random] [page#] [help] [show] \n" \
								"\t^7    Search for maps by name \n" \
								"\t^3<map>^7 Search for this term \n" \
								"\t^3<+/- features>^7 Limit search results by map features (weapons, items or functions) ie: ^5!find +rl +haste -jumppad +slick  \n" \
								"\t^3[random]^7 randomize the returned results, otherwise its sorted by total number of records for that map \n" \
								"\t^3[page#]^7 jump to the next page in the results, ie: ^5!find dfwc page3 \n" \
								"\t^3[help]^7 show usage and print all map features \n\n\""

#define RS_FIND_ROWS			RS_DATA_FIND_ROWS	// legacy MAX_LIMIT_LENGTH
// the legacy code printed at most 9 entries of a page and said " ..." after;
// a last page of exactly 9 entries ends with the ellipsis too, that is what the
// legacy "if (i > 8)" test did
#define RS_FIND_PAGE_ENTRIES	9
// one grid cell: the entry with its "%-30s" padding and a long map name
#define RS_FIND_ENTRY			160
#define RS_FIND_LINE			1024
#define RS_FIND_WORDS			256		// the !find help list of one kind

typedef struct rs_find_s {
	rs_mapfind_req_t	req;		// term, feature filters, order, offset
	rs_mapfind_t		page;		// the answer
	qboolean			show;
	qboolean			failed;
	char				error[256];
	rs_reply_t			reply;
} rs_find_s;


/*
===============
RS_FindUsage / RS_FindHelp

Both are pure text of the legacy module, they are sent on the main thread.
===============
*/
static void RS_FindUsage( client_t *cl ) {
	SV_SendServerCommand( cl, RS_FIND_USAGE );
}


static void RS_FindHelp( client_t *cl, qboolean show ) {
	char	words[RS_FIND_WORDS];
	client_t *to = show ? NULL : cl;

	SV_SendServerCommand( to, RS_FIND_USAGE_DETAILED );

	// the legacy list walked the tables, every name followed by one space
	if ( RS_FeatureWords( RS_FEATURE_WEAPONS, words, sizeof( words ) ) >= 0 ) {
		SV_SendServerCommand( to, RS_FIND_PLACE, "Weapons:", words );
	}
	if ( RS_FeatureWords( RS_FEATURE_ITEMS, words, sizeof( words ) ) >= 0 ) {
		SV_SendServerCommand( to, RS_FIND_PLACE, "Items:", words );
	}
	if ( RS_FeatureWords( RS_FEATURE_FUNCS, words, sizeof( words ) ) >= 0 ) {
		SV_SendServerCommand( to, RS_FIND_PLACE, "Functions:", words );
	}
}


/*
===============
RS_FindPrintPage

Worker thread: the grid of one page, three entries per line.
===============
*/
static void RS_FindPrintPage( rs_find_s *find, const rs_mapfind_t *page ) {
	char	line[RS_FIND_LINE];
	char	name[RS_FIND_ENTRY];
	char	entry[RS_FIND_ENTRY];
	char	records[16];
	int		used = 0;
	int		column = 0;
	int		index = 0;

	line[0] = '\0';

	while ( index < page->count && index < RS_FIND_PAGE_ENTRIES ) {
		RS_ChatEscape( page->row[index].map, name, sizeof( name ) );
		Com_sprintf( records, sizeof( records ), "%i", page->row[index].records );
		Com_sprintf( entry, sizeof( entry ), ( index & 1 ) ? RS_FIND_ENTRY_COLOR2 : RS_FIND_ENTRY_COLOR1,
			name, records );

		if ( used + (int)strlen( entry ) + 40 > (int)sizeof( line ) ) {
			RS_ReplyPlayer( &find->reply, "print \"%s\n\"", line );
			used = 0;
			line[0] = '\0';
			column = 0;
		}

		// legacy "%-30s" per entry, the colour codes count as characters
		memcpy( line + used, entry, strlen( entry ) + 1 );
		used += (int)strlen( entry );
		if ( used < 30 * ( column + 1 ) ) {
			int pad = 30 * ( column + 1 ) - used;

			memset( line + used, ' ', pad );
			used += pad;
			line[used] = '\0';
		}

		index++;
		if ( ++column == 3 ) {
			RS_ReplyPlayer( &find->reply, "print \"%s\n\"", line );
			used = 0;
			line[0] = '\0';
			column = 0;
		}
	}

	if ( column != 0 ) {
		RS_ReplyPlayer( &find->reply, "print \"%s\n\"", line );
	}
}


static void RS_FindWork( rs_job_t *job ) {
	rs_find_s	*find = (rs_find_s *)RS_JobData( job );
	rs_err_t	err;
	char		term[RS_CMDLIB_ARG_LEN];
	char		entry[RS_FIND_ENTRY];

	RS_ReplyInit( &find->reply, find->show );

	if ( !RS_DataMapFind( &find->req, &find->page, &err ) ) {
		find->failed = qtrue;
		Q_strncpyz( find->error, err.text, sizeof( find->error ) );
		return;
	}

	// legacy: we are overpaged, so show the first page
	if ( find->page.total > 0 && RS_PagingClamp( find->req.startat, find->page.count ) != find->req.startat ) {
		find->req.startat = 0;
		if ( !RS_DataMapFind( &find->req, &find->page, &err ) ) {
			find->failed = qtrue;
			Q_strncpyz( find->error, err.text, sizeof( find->error ) );
			return;
		}
	}

	RS_ChatEscape( find->req.term, term, sizeof( term ) );

	// no match, or the two counts disagree, which they cannot on a consistent table
	if ( find->page.total <= 0 || find->page.count <= 0 ) {
		RS_ReplyPlayer( &find->reply, RS_FIND_NORESULTS );
		RS_ReplyPlayer( &find->reply, "print \"\n\"" );
		return;
	}

	if ( find->page.total == 1 ) {
		// a single map: the entry is the whole answer, the legacy code sent
		// the header and the entry in one line
		char	name[RS_FIND_ENTRY];
		char	records[16];

		RS_ChatEscape( find->page.row[0].map, name, sizeof( name ) );
		Com_sprintf( records, sizeof( records ), "%i", find->page.row[0].records );
		Com_sprintf( entry, sizeof( entry ), RS_FIND_ENTRY_COLOR2, name, records );
		RS_ReplyPlayer( &find->reply, RS_FIND_SINGLE, find->page.total, term, entry );
		return;
	}

	RS_ReplyPlayer( &find->reply, RS_FIND_MULTIPLE, find->page.total, term );
	RS_FindPrintPage( find, &find->page );

	// the legacy page held 12 rows but printed 9 and an ellipsis
	if ( find->page.count >= RS_FIND_PAGE_ENTRIES ) {
		RS_ReplyPlayer( &find->reply, RS_FIND_MORE );
	} else {
		RS_ReplyPlayer( &find->reply, "print \"\n\"" );
	}
}


static void RS_FindDone( rs_job_t *job ) {
	rs_find_s	*find = (rs_find_s *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );
	RS_HeavyCommandFinished( RS_HEAVY_FIND );

	if ( find->failed ) {
		Com_Printf( "^1RecordSystem: !find query failed: %s^7\n", find->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &find->reply, clientNum );
}


/*
===============
RS_FindAddFeature

Adds one "+feature"/"-feature" word to the filters of the request.  A word that
is no feature is ignored, so are filters beyond RS_DATA_FEATURE_MAX.
===============
*/
static void RS_FindAddFeature( rs_find_s *find, const char *word ) {
	rs_mapfeature_t	*feature;

	if ( word[0] != '+' && word[0] != '-' ) {
		return;
	}
	if ( find->req.featureCount >= RS_DATA_FEATURE_MAX ) {
		return;
	}

	feature = &find->req.feature[find->req.featureCount];
	if ( !RS_FeatureLookup( word + 1, &feature->kind, &feature->bit ) ) {
		return;
	}
	feature->exclude = ( word[0] == '-' ) ? qtrue : qfalse;
	find->req.featureCount++;
}


/*
===============
RS_CmdFind

!find <map>|<+features>|<-features> [random] [page#] [help] [show]
===============
*/
void RS_CmdMapFind( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_find_s		*find;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;
	qboolean		help = qfalse;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, 0, -1, RS_FIND_ROWS );
	RS_ParseCommonArgs( argv, argc, &args );

	// the legacy echo happened before the help and the usage answer
	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	for ( i = 0; i < args.count; i++ ) {
		if ( !Q_stricmpn( args.arg[i], "help", 4 ) || !Q_stricmp( args.arg[i], "features" ) ||
			!Q_stricmp( args.arg[i], "legend" ) ) {
			help = qtrue;
		}
	}

	if ( help ) {
		RS_FindHelp( cl, args.show );
		RS_CommandFinished( clientNum );
		return;
	}

	if ( argc == 0 || ( argc == 1 && args.show ) ) {
		RS_FindUsage( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	find = (rs_find_s *)calloc( 1, sizeof( *find ) );
	if ( find == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	find->show = args.show;
	find->req.startat = args.startat;

	for ( i = 0; i < args.count; i++ ) {
		const char *word = args.arg[i];

		if ( word[0] == '+' || word[0] == '-' ) {
			RS_FindAddFeature( find, word );
		} else if ( !Q_stricmpn( word, "page", 4 ) ) {
			find->req.startat = RS_PageStartat( word, RS_FIND_ROWS, find->req.startat );
		} else if ( !Q_stricmpn( word, "random", 6 ) ) {
			find->req.random = qtrue;
		} else {
			// the legacy loop kept the last word that is not a keyword
			Q_strncpyz( find->req.term, word, sizeof( find->req.term ) );
		}
	}

	if ( !RS_HeavyCommandAllow( RS_HEAVY_FIND ) ) {
		free( find );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_FindWork, RS_FindDone );
	if ( job == NULL ) {
		free( find );
		RS_HeavyCommandFinished( RS_HEAVY_FIND );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, find, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_HeavyCommandFinished( RS_HEAVY_FIND );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
