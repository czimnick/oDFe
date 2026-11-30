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
// rs_cmd_popular.c -- ported "!popular" module (modules/popular/popular.c)
//
// The four counts of the record history: maps, players, countries and
// modes, over a time range and optionally one ruleset.
//
// Deviations from the legacy module:
//  * the four kinds share one request path instead of four copied blocks.
//  * the bar length is RS_PopularBarLen(); it checks for a zero maximum
//    before dividing.
//  * a keyword is matched exactly, not by prefix: a map called "maple" no
//    longer selects the map list, "alltime"/"all" is the all time list.
//  * a "last<days>" count is capped at RS_CMDLIB_MAX_DAYS.
//  * the page number is the logical position (i + startat) for every kind.
//  * "ctf" selects the game modes (mode > 0) and no run record.
//  * players without a country are not counted.
//  * a failed API call answers the shared "can't reach the record service" text.
//
// Cost note: a count over a long time range is an expensive API call, treat
// it accordingly (see RS_CMDLIB_HEAVY_COOLDOWN).
//

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/popular/popular.c
#define RS_POPULAR_USAGE			"print \"^1-> ^2Usage: !popular [map|player|country|mode] [last#] [alltime] [show]^7\n\""
#define RS_POPULAR_LINE1			"print \"\n^3  mDd-Records Popular %s ^5| ^3%s^1%s ^7\n\""
#define RS_POPULAR_HR2				"print \"^5-----------------------------------------------------^7\n\""
#define RS_POPULAR_PLACE			"print \"^3%3i. ^3(^7%*i^3)  ^7%-*s ^7\n\""
#define RS_POPULAR_PLACE_GRAPH		"print \"^3%3i. ^3(^7%*i^3)  ^7%-*s ^0[^1%-10s^0] ^7\n\""

// legacy MAX_COLS_LENGTH
#define RS_POPULAR_COLS				20
#define RS_POPULAR_DEFAULT_DAYS		30

typedef struct rs_popular_s {
	int			physic;
	int			mode;
	int			days;
	int			startat;
	qboolean	ruleset;
	qboolean	ctf;
	qboolean	graph;
	qboolean	toAll;
	rs_popular_kind_t kind;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_popular_s;


static const char *RS_PopularLabel( rs_popular_kind_t kind ) {
	switch ( kind ) {
	case RS_POPULAR_PLAYER:
		return "Players";
	case RS_POPULAR_COUNTRY:
		return "Countries";
	case RS_POPULAR_MODE:
		return "Modes";
	case RS_POPULAR_MAP:
	default:
		return "Maps";
	}
}


static void RS_PopularWork( rs_job_t *job ) {
	rs_popular_s	*pop = (rs_popular_s *)RS_JobData( job );
	rs_popularreq_t	req;
	rs_popularrow_t	rows[RS_CMDLIB_PAGE];
	rs_err_t		err;
	char			physicString[RS_CMDLIB_PHYSIC_LEN];
	char			fromdaysString[48];
	char			ranking[11];
	int				count = 0;
	int				maxcount = 0;
	int				width1;
	int				width2;
	int				i;

	RS_ReplyInit( &pop->reply, pop->toAll );

	physicString[0] = '\0';
	if ( pop->ctf ) {
		Q_strncpyz( physicString, "ctf", sizeof( physicString ) );
	} else if ( pop->ruleset ) {
		RS_PhysicModeString( pop->physic, pop->mode, physicString, sizeof( physicString ) );
	}
	fromdaysString[0] = '\0';
	if ( pop->days > 0 ) {
		Com_sprintf( fromdaysString, sizeof( fromdaysString ), "Last ^7%i ^3days ", pop->days );
	}

	req.kind = pop->kind;
	req.days = pop->days;
	req.ctf = pop->ctf;
	req.ruleset = pop->ruleset;
	req.physic = pop->physic;
	req.mode = pop->mode;
	req.startat = pop->startat;
	if ( !RS_DataPopular( &req, rows, &count, RS_CMDLIB_PAGE, &err ) ) {
		pop->failed = qtrue;
		Q_strncpyz( pop->error, err.text, sizeof( pop->error ) );
		return;
	}

	RS_ReplyPlayer( &pop->reply, RS_POPULAR_LINE1, RS_PopularLabel( pop->kind ), fromdaysString, physicString );
	RS_ReplyPlayer( &pop->reply, RS_POPULAR_HR2 );

	for ( i = 0; i < count; i++ ) {
		const rs_popularrow_t	*row = &rows[i];
		char					name[RS_VISNAME_LEN];
		char					detail[RS_VISNAME_LEN];
		int						index = i + 1;
		int						bar;

		if ( index == 1 ) {
			maxcount = row->count;
		}
		bar = pop->graph ? RS_PopularBarLen( row->count, maxcount ) : 0;
		memset( ranking, '-', sizeof( ranking ) - 1 );
		ranking[bar] = '\0';

		detail[0] = '\0';
		switch ( pop->kind ) {
		case RS_POPULAR_PLAYER:
			RS_ChatEscape( row->name, name, sizeof( name ) );
			Q_strncpyz( detail, row->detail, sizeof( detail ) );
			width1 = 4;
			width2 = RS_POPULAR_COLS;
			if ( (int)strlen( name ) > (int)strlen( detail ) ) {
				width2 += (int)( strlen( name ) - strlen( detail ) );
			}
			break;
		case RS_POPULAR_COUNTRY:
			{
				char code[16];
				int c;

				for ( c = 0; c < (int)sizeof( code ) - 1 && row->name[c] != '\0'; c++ ) {
					char ch = row->name[c];

					code[c] = ( ch >= 'a' && ch <= 'z' ) ? (char)( ch - 'a' + 'A' ) : ch;
				}
				code[c] = '\0';
				RS_ChatEscape( code, name, sizeof( name ) );
			}
			width1 = 5;
			width2 = RS_POPULAR_COLS - 1;
			break;
		case RS_POPULAR_MODE:
			RS_PhysicModeString( row->physic, row->mode, name, sizeof( name ) );
			width1 = 6;
			width2 = RS_POPULAR_COLS - 2;
			break;
		case RS_POPULAR_MAP:
		default:
			RS_ChatEscape( row->name, name, sizeof( name ) );
			width1 = 4;
			width2 = RS_POPULAR_COLS;
			break;
		}

		if ( pop->graph ) {
			RS_ReplyPlayer( &pop->reply, RS_POPULAR_PLACE_GRAPH,
				index + pop->startat, width1, row->count, width2, name, ranking );
		} else {
			RS_ReplyPlayer( &pop->reply, RS_POPULAR_PLACE,
				index + pop->startat, width1, row->count, width2, name );
		}
	}
}


static void RS_PopularDone( rs_job_t *job ) {
	rs_popular_s	*pop = (rs_popular_s *)RS_JobData( job );
	int				clientNum = RS_JobClientNum( job );
	client_t		*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );
	RS_HeavyCommandFinished( RS_HEAVY_POPULAR );

	if ( pop->failed ) {
		Com_Printf( "^1RecordSystem: !popular query failed: %s^7\n", pop->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &pop->reply, clientNum );
}


/*
===============
RS_CmdPopular

!popular [map|player|country|mode] [last#|lastday/lastweek/lastmonth/lastyear]
         [alltime] [show] [ctf] [nograph] [startat#]
===============
*/
void RS_CmdPopular( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_popular_s	*pop;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;
	qboolean		help = qfalse;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, RS_CurrentPhysic(), RS_CurrentMode(), RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	pop = (rs_popular_s *)calloc( 1, sizeof( *pop ) );
	if ( pop == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	pop->physic = args.physic;
	pop->mode = args.mode;
	pop->ruleset = args.ruleset;
	pop->startat = args.startat;
	if ( pop->startat > RS_CMDLIB_MAX_PAGE ) {
		pop->startat = RS_CMDLIB_MAX_PAGE;
	}
	pop->toAll = args.show;
	pop->days = RS_POPULAR_DEFAULT_DAYS;
	pop->graph = qtrue;
	pop->kind = RS_POPULAR_MAP;

	for ( i = 0; i < args.count; i++ ) {
		const char *word = args.arg[i];
		int			days;

		if ( !Q_stricmp( word, "map" ) ) {
			pop->kind = RS_POPULAR_MAP;
		} else if ( !Q_stricmp( word, "player" ) ) {
			pop->kind = RS_POPULAR_PLAYER;
		} else if ( !Q_stricmp( word, "country" ) || !Q_stricmp( word, "countries" ) ) {
			pop->kind = RS_POPULAR_COUNTRY;
		} else if ( !Q_stricmp( word, "mode" ) ) {
			pop->kind = RS_POPULAR_MODE;
		} else if ( !Q_stricmp( word, "ctf" ) ) {
			pop->ctf = qtrue;
		} else if ( !Q_stricmp( word, "nograph" ) ) {
			pop->graph = qfalse;
		} else if ( !Q_stricmp( word, "help" ) ) {
			help = qtrue;
		} else if ( RS_PopularDays( word, &days ) ) {
			pop->days = days;
		}
	}

	if ( help ) {
		SV_SendServerCommand( cl, RS_POPULAR_USAGE );
		RS_CommandFinished( clientNum );
		free( pop );
		return;
	}

	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	if ( !RS_HeavyCommandAllow( RS_HEAVY_POPULAR ) ) {
		free( pop );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_PopularWork, RS_PopularDone );
	if ( job == NULL ) {
		free( pop );
		RS_HeavyCommandFinished( RS_HEAVY_POPULAR );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, pop, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_HeavyCommandFinished( RS_HEAVY_POPULAR );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
