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
// rs_cmd_rank.c -- ported "!rank" module (modules/rank/rank.c)
//
// "!rank [number] [map] [physic.mode]" prints the record of one rank and, when
// several players share it, the names of the whole tie group.
//
// Deviations from the legacy module:
//  * the record of the requested rank comes from RS_DataRankAt().  The answer
//    is the tie group with the highest rank <= the requested number, so
//    "!rank 7" shows the two players of rank 6 when rank 7 does not exist, and
//    a number behind the last record shows the last record
//  * the tie group is one API call (RS_DataRankTies)
//  * the names of the tie group are appended to the bounded reply buffer, a
//    group size that is a multiple of eight cannot write in front of it
//  * the ruleset is the shared one of rs_data.h: mode -1 and 0 are one "run"
//    ruleset
//  * a failed API call answers the shared "can't reach the record service" text
//    instead of "no time on this rank"
//  * the map word goes through RS_MapNameClean and every name is escaped
//  * a word that is a decimal number is the rank, every other word is the map
//    name; the legacy test was atoi(word) > 0 plus "does the word contain a
//    letter", so "!rank 5st1" quietly ranked 5 on the map "5st1"
//  * the command is always echoed and always broadcast, like the legacy module
//    (it passed arg_show = 1 to print_user_cmd_to_chat() and to the replies)

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <errno.h>
#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/rank/rank.c, the legacy %s of the numbers are %i
#define RS_RANK_WITH_DIF			"chat \"^7%s^2 is rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0]^7\""
#define RS_RANK_WITHOUT_DIF			"chat \"^7%s^2 is rank ^3%i ^2of ^3%i ^2with ^3%s^7\""
#define RS_RANK_MAP_WITH_DIF		"chat \"^7%s^2 is rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0] ^2on ^3%s ^0[^1%s^0]^7\""
#define RS_RANK_MAP_WITHOUT_DIF		"chat \"^7%s^2 is rank ^3%i ^2of ^3%i ^2with ^3%s ^2on ^3%s ^0[^1%s^0]^7\""
#define RS_RANK_TIE_WITH_DIF		"chat \"^7%s^2are tied at rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0]^7\""
#define RS_RANK_TIE_WITHOUT_DIF		"chat \"^7%s^2are tied at rank ^3%i ^2of ^3%i ^2with ^3%s^7\""
#define RS_RANK_TIE_MAP_WITH_DIF	"chat \"^7%s^2are tied at rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0] ^2on ^3%s ^0[^1%s^0]^7\""
#define RS_RANK_TIE_MAP_WITHOUT_DIF	"chat \"^7%s^2are tied at rank ^3%i ^2of ^3%i ^2with ^3%s ^2on ^3%s ^0[^1%s^0]^7\""
#define RS_RANK_NO_TIME				"chat \"^7%s^2, no time on this rank...^7\""

// the tie summary line has a space where the single line has the name
#define RS_RANK_TIE_NAME			" "
// the largest "!rank <n> <map>" number the legacy atoi() accepted
#define RS_RANK_MAX_NUMBER			1000000

typedef struct rs_rankcmd_s {
	char		map[RS_CMDLIB_ARG_LEN];
	char		clientname[MAX_NAME_LENGTH];
	int			physic;
	int			mode;
	int			rank;
	qboolean	show_map;			// legacy arg_map
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_rankcmd_s;


/*
===============
RS_RankCmdTieNames

Worker thread: the names of the tie group, eight per line like the legacy
"if ((i % 8) == 0)" flush; the last line knows that it ends the list.
===============
*/
static void RS_RankCmdTieNames( rs_reply_t *reply, const rs_rankties_t *ties ) {
	char		names[RS_CMDLIB_TIE_NAMES][RS_VISNAME_LEN];
	const char	*chunk[RS_CMDLIB_TIE_NAMES];
	int			total = ties->count;
	int			used = 0;
	int			seen = 0;
	int			i;

	for ( i = 0; i < total; i++ ) {
		RS_ChatEscape( ties->visname[i], names[used], sizeof( names[used] ) );
		chunk[used] = names[used];
		used++;
		seen++;

		if ( used == RS_CMDLIB_TIE_NAMES ) {
			RS_ReplyRankTieNames( reply, chunk, used, seen - used, ( seen == total ) ? qtrue : qfalse );
			used = 0;
		}
	}

	if ( used > 0 ) {
		RS_ReplyRankTieNames( reply, chunk, used, seen - used, qtrue );
	}
}


static void RS_RankCmdNoTime( rs_rankcmd_s *rc ) {
	char name[MAX_NAME_LENGTH];

	RS_ChatEscape( rc->clientname, name, sizeof( name ) );
	RS_ReplyPlayer( &rc->reply, RS_RANK_NO_TIME, name );
}


static void RS_RankCmdWork( rs_job_t *job ) {
	rs_rankcmd_s	*rc = (rs_rankcmd_s *)RS_JobData( job );
	rs_rankpos_s	pos;
	rs_rankties_t	ties;
	rs_err_t		err;
	char			physic[RS_CMDLIB_PHYSIC_LEN];
	char			dftime[RS_CMDLIB_DFTIME_LEN];
	char			dif[RS_CMDLIB_DFTIME_LEN];
	char			name[RS_VISNAME_LEN];

	RS_ReplyInit( &rc->reply, qtrue );
	RS_PhysicModeString( rc->physic, rc->mode, physic, sizeof( physic ) );

	if ( !RS_DataRankAt( rc->map, rc->physic, rc->mode, rc->rank, &pos, &err ) ) {
		rc->failed = qtrue;
		Q_strncpyz( rc->error, err.text, sizeof( rc->error ) );
		return;
	}
	if ( !pos.found ) {
		RS_RankCmdNoTime( rc );
		return;
	}

	RS_MStimeToDFTime( pos.mstime, 0, dftime, sizeof( dftime ) );
	RS_DiffString( pos.mstime, pos.record, 2, dif, sizeof( dif ) );

	if ( !RS_DataRankTies( rc->map, rc->physic, rc->mode, pos.mstime, &ties, &err ) ) {
		rc->failed = qtrue;
		Q_strncpyz( rc->error, err.text, sizeof( rc->error ) );
		return;
	}

	if ( ties.count == 0 ) {
		// the record was deleted between the two API calls
		RS_RankCmdNoTime( rc );
		return;
	}

	if ( ties.count == 1 ) {
		RS_ChatEscape( ties.visname[0], name, sizeof( name ) );

		if ( pos.dfrank == 1 ) {
			RS_ReplyPlayer( &rc->reply, rc->show_map ? RS_RANK_MAP_WITHOUT_DIF : RS_RANK_WITHOUT_DIF,
				name, pos.dfrank, pos.count, dftime, rc->map, physic );
		} else {
			RS_ReplyPlayer( &rc->reply, rc->show_map ? RS_RANK_MAP_WITH_DIF : RS_RANK_WITH_DIF,
				name, pos.dfrank, pos.count, dftime, dif, rc->map, physic );
		}
		return;
	}

	// a tie: the names, then the summary line
	RS_RankCmdTieNames( &rc->reply, &ties );

	if ( pos.dfrank == 1 ) {
		RS_ReplyPlayer( &rc->reply, rc->show_map ? RS_RANK_TIE_MAP_WITHOUT_DIF : RS_RANK_TIE_WITHOUT_DIF,
			RS_RANK_TIE_NAME, pos.dfrank, pos.count, dftime, rc->map, physic );
	} else {
		RS_ReplyPlayer( &rc->reply, rc->show_map ? RS_RANK_TIE_MAP_WITH_DIF : RS_RANK_TIE_WITH_DIF,
			RS_RANK_TIE_NAME, pos.dfrank, pos.count, dftime, dif, rc->map, physic );
	}
}


static void RS_RankCmdDone( rs_job_t *job ) {
	rs_rankcmd_s	*rc = (rs_rankcmd_s *)RS_JobData( job );
	int				clientNum = RS_JobClientNum( job );
	client_t		*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( rc->failed ) {
		Com_Printf( "^1RecordSystem: !rank query failed: %s^7\n", rc->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &rc->reply, clientNum );
}


/*
===============
RS_CmdRank

!rank [number] [map] [physic.mode]
===============
*/
void RS_CmdRank( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_rankcmd_s	*rc;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, RS_CurrentPhysic(), RS_CurrentMode(), RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	rc = (rs_rankcmd_s *)calloc( 1, sizeof( *rc ) );
	if ( rc == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	for ( i = 0; i < args.count; i++ ) {
		int number = 0;

		if ( !RS_ParseInt( args.arg[i], 0, RS_RANK_MAX_NUMBER, &number ) || number <= 0 ) {
			RS_MapNameClean( args.arg[i], rc->map, sizeof( rc->map ) );
			rc->show_map = qtrue;
		} else {
			rc->rank = number;
		}
	}

	if ( rc->rank <= 0 ) {
		// no number, show the top rank
		rc->rank = 1;
	}
	if ( rc->map[0] == '\0' ) {
		RS_CurrentMapName( rc->map, sizeof( rc->map ) );
	}

	rc->physic = args.physic;
	rc->mode = args.mode;
	Q_strncpyz( rc->clientname, cl->name, sizeof( rc->clientname ) );

	RS_ChatEchoCommand( cl, firstArg );

	job = RS_JobNew( clientNum, RS_RankCmdWork, RS_RankCmdDone );
	if ( job == NULL ) {
		free( rc );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, rc, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
