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
// rs_cmd_ratemap.c -- ported "!ratemap" module (modules/ratemap/ratemap.c)
//
// The vote itself never worked in the legacy module: it always reported
// "rated within the last 24 hours".  Here the vote is one API call
// (RS_DataRateMap) that answers whether it was accepted and the rating block of
// the map.
//
// Deviations from the legacy module:
//  * the address is the client address the engine knows (bare host, as for the
//    bans and the blacklist) instead of the "ip" userinfo key, which a client
//    can set to anything
//  * a rating outside 1..5 is refused with the usage line, "show" or not
//  * the map name is lower cased and stripped of control characters
//    (RS_MapNameClean) and matched exactly, so the "_" of a map name is a
//    plain character
//  * a map that is not in the catalogue answers with the legacy error text of
//    the module
//  * the stats block is the one the API returns after the vote

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/ratemap/ratemap.c
#define RS_RATEMAP_USAGE		"print \"description\n^3usage: ^5!ratemap [skill | rate] <number> [show]^7\n\""
#define RS_RATEMAP_ALREADY		"chat \"\n^5You have rated this map within the last 24 hours.^7\""
#define RS_RATEMAP_THANKS		"chat \"\n%s, thank you for rating this map.\""
#define RS_RATEMAP_ERROR		"print \"%s, sorry an error occured. Please try again later.\n\""
#define RS_RATEMAP_STATS		"print \"\n^3   Map rates/skills^5\n----------------------------^7\n Ratecount:  ^5%s^7\n Rateavg:    ^5%s^7\n Skillcount: ^5%s^7\n Skillavg:   ^5%s^7\n\""

#define RS_RATEMAP_RATE			0
#define RS_RATEMAP_SKILL		1

typedef struct rs_ratemap_s {
	char		map[RS_CMDLIB_MAPNAME];
	char		name[MAX_NAME_LENGTH];
	char		addr[64];
	int			mode;		// RS_RATEMAP_RATE, RS_RATEMAP_SKILL or -1 = stats
	int			value;		// 1..5
	qboolean	show;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_ratemap_s;

/*
===============
RS_RateMapPrintStats

The "Map rates/skills" block of the map row.
===============
*/
static void RS_RateMapPrintStats( rs_ratemap_s *rm, const rs_maprates_t *rates ) {
	if ( !rates->found ) {
		return;
	}
	RS_ReplyPlayer( &rm->reply, RS_RATEMAP_STATS, rates->ratecount, rates->rateavg,
		rates->skillcount, rates->skillavg );
}


static void RS_RateMapWork( rs_job_t *job ) {
	rs_ratemap_s	*rm = (rs_ratemap_s *)RS_JobData( job );
	rs_err_t		err;
	char			name[MAX_NAME_LENGTH];

	RS_ReplyInit( &rm->reply, rm->show );

	RS_ChatEscape( rm->name, name, sizeof( name ) );

	if ( rm->mode < 0 ) {
		rs_maprates_t rates;

		// no "rate"/"skill" word: the legacy module only printed the block
		if ( !RS_DataMapRates( rm->map, &rates, &err ) ) {
			rm->failed = qtrue;
			Q_strncpyz( rm->error, err.text, sizeof( rm->error ) );
			return;
		}
		if ( !rates.found ) {
			RS_ReplyClient( &rm->reply, RS_RATEMAP_ERROR, name );
			return;
		}
		RS_RateMapPrintStats( rm, &rates );
		return;
	}

	{
		rs_maprate_t result;

		if ( !RS_DataMapRate( rm->map, rm->mode == RS_RATEMAP_SKILL, rm->value, rm->addr, &result, &err ) ) {
			rm->failed = qtrue;
			Q_strncpyz( rm->error, err.text, sizeof( rm->error ) );
			return;
		}

		switch ( result.outcome ) {
			case RS_RATE_NOMAP:
				RS_ReplyClient( &rm->reply, RS_RATEMAP_ERROR, name );
				return;
			case RS_RATE_ALREADY:
				RS_ReplyClient( &rm->reply, RS_RATEMAP_ALREADY );
				break;
			case RS_RATE_VOTED:
				RS_ReplyClient( &rm->reply, RS_RATEMAP_THANKS, name );
				break;
		}
		RS_RateMapPrintStats( rm, &result.rates );
	}
}


static void RS_RateMapDone( rs_job_t *job ) {
	rs_ratemap_s	*rm = (rs_ratemap_s *)RS_JobData( job );
	int				clientNum = RS_JobClientNum( job );
	client_t		*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( rm->failed ) {
		Com_Printf( "^1RecordSystem: !ratemap query failed: %s^7\n", rm->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &rm->reply, clientNum );
}


/*
===============
RS_CmdRateMap

!ratemap [skill | rate] <1-5> [show]
===============
*/
void RS_CmdRateMap( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_ratemap_s	*rm;
	rs_client_t		*rscl;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	rscl = RS_Client( clientNum );

	rm = (rs_ratemap_s *)calloc( 1, sizeof( *rm ) );
	if ( rm == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	rm->mode = -1;
	rm->show = args.show;
	if ( rscl != NULL ) {
		Q_strncpyz( rm->addr, rscl->ip, sizeof( rm->addr ) );
	}
	Q_strncpyz( rm->name, cl->name, sizeof( rm->name ) );

	for ( i = 0; i < args.count; i++ ) {
		const char	*word = args.arg[i];
		int			value;

		if ( !Q_stricmp( word, "rate" ) ) {
			rm->mode = RS_RATEMAP_RATE;
		} else if ( !Q_stricmp( word, "skill" ) ) {
			rm->mode = RS_RATEMAP_SKILL;
		} else if ( !Q_stricmp( word, "showrate" ) ) {
			rm->show = qtrue;
		} else if ( RS_ParseInt( word, RS_CMDLIB_RATE_MIN, RS_CMDLIB_RATE_MAX, &value ) ) {
			// a map called "3dm1" is a map, not the rating 3
			rm->value = value;
		} else {
			// the legacy loop kept the last word that is not a keyword
			RS_MapNameClean( word, rm->map, sizeof( rm->map ) );
		}
	}

	if ( rm->map[0] == '\0' ) {
		RS_CurrentMapName( rm->map, sizeof( rm->map ) );
	}

	if ( rm->mode >= 0 && !RS_RateValueValid( rm->value ) ) {
		free( rm );
		SV_SendServerCommand( cl, RS_RATEMAP_USAGE );
		RS_CommandFinished( clientNum );
		return;
	}

	// the legacy module counted the words of the command: "!ratemap rate 5"
	// is the only accepted form, anything else is a usage error unless "show"
	// asks for the answer of the others
	if ( rm->mode >= 0 && !args.show && args.count != 2 ) {
		free( rm );
		SV_SendServerCommand( cl, RS_RATEMAP_USAGE );
		RS_CommandFinished( clientNum );
		return;
	}

	if ( rm->mode < 0 && !args.show ) {
		SV_SendServerCommand( cl, RS_RATEMAP_USAGE );
	}

	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	job = RS_JobNew( clientNum, RS_RateMapWork, RS_RateMapDone );
	if ( job == NULL ) {
		free( rm );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, rm, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
