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
// rs_cmd_ranktime.c -- ported "!ranktime" module (modules/ranktime/ranktime.c)
//
// "!ranktime [time]" answers what rank a time would get on the current map.
//
// Deviations from the legacy module:
//  * the rank comes from one API call (RS_DataRankOfTime)
//  * the "of N" the legacy printed is the number of records plus one: the
//    hypothetical new record was counted as well, so a time that is slower than
//    the last record is "no rank found" although the count allowed it
//  * a failed API call answers the shared "can't reach the record service" text
//  * the ruleset is the shared one of rs_data.h (mode -1 and 0 are one "run"
//    ruleset)
//  * the last free word is the time and goes through the shared argument
//    parser, so "vq3"/"cpm"/"cpm.N" work (the legacy module only knew "show")
//    and a word that is not a df time is the usage line, like the legacy
//    atoi_dftime() returning 0 was
//  * the legacy cl->currtime fallback is not ported: the proxy zeroed that
//    field and only replaced it with a smaller value, so it never held a time
//    and the fallback never fired
//  * the name in the reply is the player name, escaped for the chat command

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/ranktime/ranktime.c, the legacy %s of the numbers
// are %i.  The two lines differ in the colour of the bracket around the
// distance: red behind a slower time, green in front of the record.
#define RS_RANKTIME_WITH_DIF		"chat \"^7%s^2, time would rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0] ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_RANKTIME_WITHOUT_DIF		"chat \"^7%s^2, time would rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^2%s^0] ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_RANKTIME_NO_RANK			"chat \"^7%s^2, no rank found on ^3%s^2 for ^3%s^7\""
#define RS_RANKTIME_USAGE			"print \"^1-> ^2Usage: !ranktime [time]^7\n\""

typedef struct rs_ranktime_s {
	char		map[RS_CMDLIB_ARG_LEN];
	char		clientname[MAX_NAME_LENGTH];
	int			physic;
	int			mode;
	int			mstime;
	qboolean	toAll;
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_ranktime_s;


static void RS_RankTimeWork( rs_job_t *job ) {
	rs_ranktime_s	*rt = (rs_ranktime_s *)RS_JobData( job );
	rs_err_t		err;
	char			physic[RS_CMDLIB_PHYSIC_LEN];
	char			dftime[RS_CMDLIB_DFTIME_LEN];
	char			dif[RS_CMDLIB_DFTIME_LEN];
	char			name[MAX_NAME_LENGTH];
	int				count = 0;
	int				record = 0;
	int				rank;

	RS_ReplyInit( &rt->reply, rt->toAll );
	RS_PhysicModeString( rt->physic, rt->mode, physic, sizeof( physic ) );
	RS_ChatEscape( rt->clientname, name, sizeof( name ) );

	// the rank the time would get is the number of better records plus one, the
	// size and the record of the ruleset come from one API call
	if ( !RS_DataRankOfTime( rt->map, rt->physic, rt->mode, rt->mstime, &rank, &err ) ||
		!RS_DataRankStats( rt->map, rt->physic, rt->mode, &count, &record, &err ) ) {
		rt->failed = qtrue;
		Q_strncpyz( rt->error, err.text, sizeof( rt->error ) );
		return;
	}

	// nothing in the ruleset is slower, so the time would be the last one plus
	// one and the legacy code found nothing to report
	if ( rank > count ) {
		RS_ReplyPlayer( &rt->reply, RS_RANKTIME_NO_RANK, name, rt->map, physic );
		return;
	}

	RS_MStimeToDFTime( rt->mstime, 0, dftime, sizeof( dftime ) );

	if ( rank == 1 ) {
		// in front of the record: the distance is time gained, shown in green
		RS_DiffString( rt->mstime, record, 1, dif, sizeof( dif ) );
		RS_ReplyPlayer( &rt->reply, RS_RANKTIME_WITHOUT_DIF,
			name, rank, count + 1, dftime, dif, rt->map, physic );
	} else {
		RS_DiffString( rt->mstime, record, 2, dif, sizeof( dif ) );
		RS_ReplyPlayer( &rt->reply, RS_RANKTIME_WITH_DIF,
			name, rank, count + 1, dftime, dif, rt->map, physic );
	}
}


static void RS_RankTimeDone( rs_job_t *job ) {
	rs_ranktime_s	*rt = (rs_ranktime_s *)RS_JobData( job );
	int				clientNum = RS_JobClientNum( job );
	client_t		*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( rt->failed ) {
		Com_Printf( "^1RecordSystem: !ranktime query failed: %s^7\n", rt->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &rt->reply, clientNum );
}


/*
===============
RS_CmdRankTime

!ranktime [time] [show]
===============
*/
void RS_CmdRankTime( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_ranktime_s	*rt;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				mstime = 0;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, RS_CurrentPhysic(), RS_CurrentMode(), RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	// the legacy loop let the last word win
	if ( args.count > 0 ) {
		mstime = RS_DFTimeToMStime( args.arg[args.count - 1] );
	}

	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	// no argument, or a word that is no time: the legacy module printed the
	// usage line to the client only
	if ( argc == 0 || mstime <= 0 ) {
		SV_SendServerCommand( args.show ? NULL : cl, RS_RANKTIME_USAGE );
		RS_CommandFinished( clientNum );
		return;
	}

	rt = (rs_ranktime_s *)calloc( 1, sizeof( *rt ) );
	if ( rt == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	Q_strncpyz( rt->clientname, cl->name, sizeof( rt->clientname ) );
	RS_CurrentMapName( rt->map, sizeof( rt->map ) );
	rt->physic = args.physic;
	rt->mode = args.mode;
	rt->mstime = mstime;
	rt->toAll = args.show;

	job = RS_JobNew( clientNum, RS_RankTimeWork, RS_RankTimeDone );
	if ( job == NULL ) {
		free( rt );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, rt, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
