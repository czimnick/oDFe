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
// rs_cmd_compare.c -- ported "!compare" module (modules/compare/compare.c)
//
// The best time of two players on every map of a ruleset, side by side, with
// the difference between them.
//
// Deviations from the legacy module:
//  * the "elo" action is dropped, the usage text no longer lists it and an
//    "elo" word is no longer a keyword
//  * one entry per map and player: the best visible record (time, then id) of
//    the player in the ruleset, as returned by the API; a map is not dropped
//    when a player has more than one visible record on it
//  * the ruleset is the shared one of rs_data.h: mode -1 and 0 are one "run"
//    ruleset
//  * a failed API call answers the shared "can't reach the record service" text
//    instead of "no entries"
//  * a name that matches several users answers the "Matched Users" list
//  * with a single name the second column is the asking player
//  * the header shows the player names as returned by the API
//  * the map argument is a substring filter, the map word goes through
//    RS_MapNameClean and every name is escaped for the chat command
//  * the legacy "debug" word (two chat lines with the parsed names and the map
//    flag) is not ported

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/compare/compare.c
#define RS_COMPARE_LINE1	"print \"\n ^3Name^7:                ^7%14s ^7%14s      ^3(^1%s^3)^7\n\""
#define RS_COMPARE_PLACE	"print \" ^3%-20s ^7%s%14s %s%14s %s%10s ^7\n\""
#define RS_COMPARE_HR1		"print \"^5-----------------------------------------------------------------^7\n\""
#define RS_COMPARE_NOENTRY	"chat \"^7%s^2, there are ^1NO^2 entries.^7\""
#define RS_COMPARE_USAGE	"print \"^1-> ^2Usage: !compare <player1> [player2] [options..] \n\
    actions: besttimes, worsttimes, userid \n\
    options: [map] [physic.mode] [startat#] [show] ^7\n\""

typedef struct rs_compare_s {
	char		name1[RS_CMDLIB_ARG_LEN];		// the player words of the command
	char		name2[RS_CMDLIB_ARG_LEN];
	char		map[RS_CMDLIB_ARG_LEN];			// empty = every map
	char		clientname[MAX_NAME_LENGTH];	// second column of the single name case
	int			physic;
	int			mode;
	int			startat;
	int			userid;							// the asking player
	qboolean	byId;							// legacy "userid" word
	qboolean	best;							// legacy "besttimes"
	qboolean	worst;							// legacy "worsttimes"
	qboolean	single;							// one name: compare with the caller
	qboolean	toAll;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_compare_s;


/*
===============
RS_CompareWork

Worker thread: resolve both players and answer the page of maps they share.
===============
*/
static void RS_CompareWork( rs_job_t *job ) {
	rs_compare_s	*cmp = (rs_compare_s *)RS_JobData( job );
	rs_userlookup_s	lookup;
	rs_err_t		err;
	rs_comparerow_t	pairs[RS_CMDLIB_PAGE];
	rs_compare_order_t	order;
	int				pairCount = 0;
	int				i;
	char			physic[RS_CMDLIB_PHYSIC_LEN];
	char			name1[RS_VISNAME_LEN];
	char			name2[RS_VISNAME_LEN];
	char			typed[RS_CMDLIB_ARG_LEN];
	int				userid1;
	int				userid2;
	int				rows = 0;

	RS_ReplyInit( &cmp->reply, cmp->toAll );
	RS_PhysicModeString( cmp->physic, cmp->mode, physic, sizeof( physic ) );

	// player 1
	if ( !RS_DataUserFind( cmp->name1, cmp->byId, &lookup, &err ) ) {
		cmp->failed = qtrue;
		Q_strncpyz( cmp->error, err.text, sizeof( cmp->error ) );
		return;
	}
	if ( lookup.count == 0 ) {
		RS_ChatEscape( cmp->name1, typed, sizeof( typed ) );
		RS_ReplyPlayer( &cmp->reply, RS_COMPARE_NOENTRY, typed );
		return;
	}
	if ( lookup.count > 1 ) {
		RS_ReplyUserMatches( &cmp->reply, cmp->name1, &lookup );
		return;
	}
	userid1 = lookup.match[0].id;
	RS_ChatEscape( lookup.match[0].strip_visname, name1, sizeof( name1 ) );

	if ( cmp->single ) {
		userid2 = cmp->userid;
		RS_ChatEscape( cmp->clientname, name2, sizeof( name2 ) );
	} else {
		if ( !RS_DataUserFind( cmp->name2, cmp->byId, &lookup, &err ) ) {
			cmp->failed = qtrue;
			Q_strncpyz( cmp->error, err.text, sizeof( cmp->error ) );
			return;
		}
		if ( lookup.count == 0 ) {
			RS_ChatEscape( cmp->name2, typed, sizeof( typed ) );
			RS_ReplyPlayer( &cmp->reply, RS_COMPARE_NOENTRY, typed );
			return;
		}
		if ( lookup.count > 1 ) {
			RS_ReplyUserMatches( &cmp->reply, cmp->name2, &lookup );
			return;
		}
		userid2 = lookup.match[0].id;
		RS_ChatEscape( lookup.match[0].strip_visname, name2, sizeof( name2 ) );
	}

	// the legacy order: the pair with the newest record first, unless
	// "besttimes"/"worsttimes" asks for the difference order
	if ( cmp->best ) {
		order = RS_COMPARE_ORDER_BEST;
	} else if ( cmp->worst ) {
		order = RS_COMPARE_ORDER_WORST;
	} else {
		order = RS_COMPARE_ORDER_NEWEST;
	}

	if ( !RS_DataCompare( userid1, userid2, cmp->map, cmp->physic, cmp->mode, order, cmp->startat,
			pairs, &pairCount, RS_CMDLIB_PAGE, &err ) ) {
		cmp->failed = qtrue;
		Q_strncpyz( cmp->error, err.text, sizeof( cmp->error ) );
		return;
	}

	for ( i = 0; i < pairCount; i++ ) {
		const char	*map = pairs[i].map;
		int			mstime1 = pairs[i].mstime1;
		int			mstime2 = pairs[i].mstime2;
		const char	*color1;
		const char	*color2;
		const char	*colorDiff;
		char		escapedMap[RS_CMDLIB_ARG_LEN * 2 + 1];
		char		dftime1[RS_CMDLIB_DFTIME_LEN];
		char		dftime2[RS_CMDLIB_DFTIME_LEN];
		char		dif[RS_CMDLIB_DFTIME_LEN];

		if ( rows == 0 ) {
			RS_ReplyPlayer( &cmp->reply, RS_COMPARE_LINE1, name1, name2, physic );
			RS_ReplyPlayer( &cmp->reply, RS_COMPARE_HR1 );
		}
		rows++;

		RS_MStimeToDFTime( mstime1, 0, dftime1, sizeof( dftime1 ) );
		RS_MStimeToDFTime( mstime2, 0, dftime2, sizeof( dftime2 ) );

		// the slower time is printed plain, the faster one in colour, the
		// difference signed (opt 2 = "+", opt 1 = "-")
		if ( mstime1 >= mstime2 ) {
			color1 = "^7";
			color2 = "^5";
			colorDiff = "^1";
			RS_MStimeToDFTime( mstime1 - mstime2, 2, dif, sizeof( dif ) );
			if ( mstime1 == mstime2 ) {
				color1 = "^5";
				colorDiff = "^7";
			}
		} else {
			color1 = "^5";
			color2 = "^7";
			colorDiff = "^2";
			RS_MStimeToDFTime( mstime2 - mstime1, 1, dif, sizeof( dif ) );
		}

		RS_ChatEscape( map, escapedMap, sizeof( escapedMap ) );
		RS_ReplyPlayer( &cmp->reply, RS_COMPARE_PLACE, escapedMap, color1, dftime1,
			color2, dftime2, colorDiff, dif );
	}

	// the legacy "there are NO entries" line when the page is empty
	if ( rows == 0 ) {
		RS_ReplyPlayer( &cmp->reply, RS_COMPARE_NOENTRY, name1 );
	}
	RS_ReplyPlayer( &cmp->reply, "print \"\n\"" );
}


static void RS_CompareDone( rs_job_t *job ) {
	rs_compare_s	*cmp = (rs_compare_s *)RS_JobData( job );
	int				clientNum = RS_JobClientNum( job );
	client_t		*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( cmp->failed ) {
		Com_Printf( "^1RecordSystem: !compare query failed: %s^7\n", cmp->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &cmp->reply, clientNum );
}


/*
===============
RS_CmdCompare

!compare <player1> [player2] [map] [physic.mode] [startat#] [show] [besttimes|worsttimes|userid]
===============
*/
void RS_CmdCompare( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	const char		*plain[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_client_t		*rscl;
	rs_compare_s	*cmp;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;
	int				count = 0;
	qboolean		best = qfalse;
	qboolean		worst = qfalse;
	qboolean		byId = qfalse;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );

	// the legacy module read its action words anywhere in the list
	for ( i = 0; i < argc; i++ ) {
		if ( !Q_stricmp( argv[i], "besttimes" ) ) {
			best = qtrue;
		} else if ( !Q_stricmp( argv[i], "worsttimes" ) ) {
			worst = qtrue;
		} else if ( !Q_stricmp( argv[i], "userid" ) ) {
			byId = qtrue;
		} else if ( !Q_stricmp( argv[i], "time" ) ) {
			// the legacy default action, kept as a word that does nothing
		} else {
			plain[count++] = argv[i];
		}
	}

	cmp = (rs_compare_s *)calloc( 1, sizeof( *cmp ) );
	if ( cmp == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	RS_InitCommonArgs( &args, RS_CurrentPhysic(), RS_CurrentMode(), RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( plain, count, &args );

	cmp->best = best;
	cmp->worst = worst;
	cmp->byId = byId;
	cmp->physic = args.physic;
	cmp->mode = args.mode;
	cmp->startat = args.startat;
	cmp->toAll = args.show;

	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	// no player word, or only "show"/a ruleset: the legacy usage block
	if ( args.count == 0 ) {
		SV_SendServerCommand( cmp->toAll ? NULL : cl, "%s", RS_COMPARE_USAGE );
		free( cmp );
		RS_CommandFinished( clientNum );
		return;
	}

	Q_strncpyz( cmp->name1, args.arg[0], sizeof( cmp->name1 ) );
	if ( args.count > 1 ) {
		Q_strncpyz( cmp->name2, args.arg[1], sizeof( cmp->name2 ) );
	}
	if ( args.count > 2 ) {
		// the legacy loop kept the last word behind the two names as the map
		RS_MapNameClean( args.arg[args.count - 1], cmp->map, sizeof( cmp->map ) );
	}

	if ( args.count == 1 ) {
		// "<name>": the asking player is the second column and has to be
		// logged in, the legacy answered the usage block otherwise
		rscl = RS_Client( clientNum );
		if ( rscl == NULL || rscl->userid == 0 ) {
			SV_SendServerCommand( cmp->toAll ? NULL : cl, "%s", RS_COMPARE_USAGE );
			free( cmp );
			RS_CommandFinished( clientNum );
			return;
		}
		cmp->single = qtrue;
		cmp->userid = rscl->userid;
		Q_strncpyz( cmp->clientname, cl->name, sizeof( cmp->clientname ) );
	}

	job = RS_JobNew( clientNum, RS_CompareWork, RS_CompareDone );
	if ( job == NULL ) {
		free( cmp );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, cmp, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
