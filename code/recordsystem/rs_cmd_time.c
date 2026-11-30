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
// rs_cmd_time.c -- ported "!time" module (modules/time/time.c) and "!mytime"
// module (modules/mytime/mytime.c)
//
// Both modules asked the same question and differed in the sentence they sent;
// one job answers both here, the module decides the format strings.
//
// Deviations from the legacy modules:
//  * "!time" without a name answers for the asking player (the legacy printed
//    "Usage: !time <name> [map] [physic.mode] [show]"), a player without a
//    login gets the legacy "you are NOT logged in" line
//  * the ruleset is the shared one of rs_data.h: mode -1 and 0 are one "run"
//    ruleset, so a run time is ranked once
//  * the rank, the count and the record come from the count functions of
//    rs_data.h
//  * a failed API call answers the shared "can't reach the record service" text, so
//    an unreachable API does not look like a missing record
//  * the map word goes through RS_MapNameClean (lower case, no control
//    characters, no ' " \ %) and every name is escaped for the chat command
//  * "id"/"userid" still switch the lookup to the user id, an id is compared
//    exactly
//  * the rank is the one of the best time the player has in the ruleset

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/time/time.c and modules/mytime/mytime.c, the
// numbers the legacy modules passed as strings are printed with %i
#define RS_TIME_USER_NOENTRY	"chat \"^7%s^2 does ^1NOT^2 have any entry.^7\""
#define RS_TIME_WITH_DIF		"chat \"^7%s^2 is rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0] ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_TIME_WITHOUT_DIF		"chat \"^7%s^2 is rank ^3%i ^2of ^3%i ^2with ^3%s ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_TIME_NO_TIME			"chat \"^7%s^2 has no time found on ^3%s^2 for ^3%s^7\""
#define RS_MYTIME_WITH_DIF		"chat \"^7%s^2, you are rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0] ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_MYTIME_WITHOUT_DIF	"chat \"^7%s^2, you are rank ^3%i ^2of ^3%i ^2with ^3%s ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_MYTIME_NO_TIME		"chat \"^7%s^2, no time found on ^3%s^2 for ^3%s^7\""
#define RS_TIME_NOT_LOGGEDIN	"chat \"^7%s^2, you are ^1NOT^2 logged in!^7\""

typedef struct rs_time_s {
	char		map[RS_CMDLIB_ARG_LEN];
	char		name[RS_CMDLIB_ARG_LEN];		// the name argument of "!time"
	char		visname[RS_VISNAME_LEN];		// name as returned by the API after login
	char		clientname[MAX_NAME_LENGTH];	// the legacy "!mytime" name
	int			physic;
	int			mode;
	int			userid;							// the asking player
	qboolean	have_name;
	qboolean	byId;							// legacy "id"/"userid" word
	qboolean	mytime;							// legacy "!mytime" formats
	qboolean	toAll;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_time_s;


/*
===============
RS_TimeWork

Worker thread: resolve the player and print the rank of his best time in the
ruleset of the map.
===============
*/
static void RS_TimeWork( rs_job_t *job ) {
	rs_time_s		*ts = (rs_time_s *)RS_JobData( job );
	rs_rankpos_s	pos;
	rs_err_t		err;
	char			physic[RS_CMDLIB_PHYSIC_LEN];
	char			dftime[RS_CMDLIB_DFTIME_LEN];
	char			dif[RS_CMDLIB_DFTIME_LEN];
	char			visname[RS_VISNAME_LEN];
	char			name[RS_VISNAME_LEN];
	int				userid = ts->userid;

	RS_ReplyInit( &ts->reply, ts->toAll );
	RS_PhysicModeString( ts->physic, ts->mode, physic, sizeof( physic ) );

	if ( ts->have_name ) {
		rs_userlookup_s	lookup;

		if ( !RS_DataUserFind( ts->name, ts->byId, &lookup, &err ) ) {
			ts->failed = qtrue;
			Q_strncpyz( ts->error, err.text, sizeof( ts->error ) );
			return;
		}
		if ( lookup.count == 0 ) {
			char typed[RS_CMDLIB_ARG_LEN];

			RS_ChatEscape( ts->name, typed, sizeof( typed ) );
			RS_ReplyPlayer( &ts->reply, RS_TIME_USER_NOENTRY, typed );
			return;
		}
		if ( lookup.count > 1 ) {
			// ambiguous, the legacy "Matched Users" list
			RS_ReplyUserMatches( &ts->reply, ts->name, &lookup );
			return;
		}
		userid = lookup.match[0].id;
		Q_strncpyz( visname, lookup.match[0].visname, sizeof( visname ) );
	} else {
		Q_strncpyz( visname, ts->visname, sizeof( visname ) );
	}

	// "!mytime" named the player, "!time" the name returned by the API
	RS_ChatEscape( ts->mytime ? ts->clientname : visname, name, sizeof( name ) );

	if ( !RS_DataTimeOf( userid, ts->map, ts->physic, ts->mode, &pos, &err ) ) {
		ts->failed = qtrue;
		Q_strncpyz( ts->error, err.text, sizeof( ts->error ) );
		return;
	}

	if ( !pos.found ) {
		RS_ReplyPlayer( &ts->reply, ts->mytime ? RS_MYTIME_NO_TIME : RS_TIME_NO_TIME,
			name, ts->map, physic );
		return;
	}

	RS_MStimeToDFTime( pos.mstime, 0, dftime, sizeof( dftime ) );
	RS_DiffString( pos.mstime, pos.record, 2, dif, sizeof( dif ) );

	// the legacy modules printed no distance for the record holder
	if ( pos.dfrank == 1 ) {
		RS_ReplyPlayer( &ts->reply, ts->mytime ? RS_MYTIME_WITHOUT_DIF : RS_TIME_WITHOUT_DIF,
			name, pos.dfrank, pos.count, dftime, ts->map, physic );
	} else {
		RS_ReplyPlayer( &ts->reply, ts->mytime ? RS_MYTIME_WITH_DIF : RS_TIME_WITH_DIF,
			name, pos.dfrank, pos.count, dftime, dif, ts->map, physic );
	}
}


static void RS_TimeDone( rs_job_t *job ) {
	rs_time_s	*ts = (rs_time_s *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( ts->failed ) {
		Com_Printf( "^1RecordSystem: !time query failed: %s^7\n", ts->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &ts->reply, clientNum );
}


/*
===============
RS_TimeCommand

Main thread.  mytime is the legacy "!mytime" module: the asking player, the
legacy mytime sentences and a broadcast, "!time" is the module with the name
argument.
===============
*/
static void RS_TimeCommand( client_t *cl, int firstArg, qboolean mytime ) {
	const char		*argv[RS_CMDLIB_ARGS];
	const char		*plain[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_client_t		*rscl;
	rs_time_s		*ts;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				last;
	int				argc;
	int				count = 0;
	int				i;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );

	ts = (rs_time_s *)calloc( 1, sizeof( *ts ) );
	if ( ts == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	// the legacy modules read "id"/"userid" anywhere in the argument list
	for ( i = 0; i < argc; i++ ) {
		if ( !Q_stricmp( argv[i], "id" ) || !Q_stricmp( argv[i], "userid" ) ) {
			ts->byId = qtrue;
			continue;
		}
		plain[count++] = argv[i];
	}

	RS_InitCommonArgs( &args, RS_CurrentPhysic(), RS_CurrentMode(), RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( plain, count, &args );

	// the legacy loop took the first free word as the name of "!time" and every
	// further one as the map, so the last free word is the map
	if ( !mytime && args.count >= 1 ) {
		Q_strncpyz( ts->name, args.arg[0], sizeof( ts->name ) );
		ts->have_name = qtrue;
	}
	last = ts->have_name ? args.count - 2 : args.count - 1;
	if ( last >= 0 ) {
		RS_MapNameClean( args.arg[args.count - 1], ts->map, sizeof( ts->map ) );
	} else {
		RS_CurrentMapName( ts->map, sizeof( ts->map ) );
	}

	ts->physic = args.physic;
	ts->mode = args.mode;
	ts->mytime = mytime;
	ts->toAll = mytime ? qtrue : args.show;

	rscl = RS_Client( clientNum );
	if ( !ts->have_name ) {
		// the legacy "!mytime" required a login, "!time" without a name is the
		// same question about the asking player
		if ( rscl->userid == 0 ) {
			char name[MAX_NAME_LENGTH];

			RS_ChatEscape( cl->name, name, sizeof( name ) );
			SV_SendServerCommand( cl, RS_TIME_NOT_LOGGEDIN, name );
			RS_CommandFinished( clientNum );
			free( ts );
			return;
		}
		ts->userid = rscl->userid;
		Q_strncpyz( ts->visname, rscl->visname, sizeof( ts->visname ) );
	}
	Q_strncpyz( ts->clientname, cl->name, sizeof( ts->clientname ) );

	if ( ts->toAll ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	job = RS_JobNew( clientNum, RS_TimeWork, RS_TimeDone );
	if ( job == NULL ) {
		free( ts );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, ts, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}


/*
===============
RS_CmdTime

!time [nick] [map] [physic.mode] [show] [id]
===============
*/
void RS_CmdTime( client_t *cl, int firstArg ) {
	RS_TimeCommand( cl, firstArg, qfalse );
}


/*
===============
RS_CmdMyTime

!mytime [map] [physic.mode]
===============
*/
void RS_CmdMyTime( client_t *cl, int firstArg ) {
	RS_TimeCommand( cl, firstArg, qtrue );
}

#endif // USE_RECORDSYSTEM && DEDICATED
