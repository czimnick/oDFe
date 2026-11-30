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
// rs_cmd_random.c -- ported "!random" module (modules/random/random.c)
//
// Deviations from the legacy module:
//  * the entries are appended to the bounded reply buffer, not to fixed size
//    strings.
//  * the maps of one call are a random pick of the API, every entry is an
//    independent pick, so "dfwc2011a/b/c" do not come out together.
//  * the ruleset words are the shared run normalisation of rs_data.h
//    ("!popular", "!top"): mode -1 and 0 are one run ruleset, a ctf record is
//    a mode > 0.
//  * the limit parsing is one loop, the mode word is read case insensitively
//    and the current mode comes from the main thread (defrag_mode), not from
//    a worker
//  * the map names of the entries are escaped for the "chat" command

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/random/random.c
#define RS_RANDOM_ENTRY_COLOR1	"^5%s^3(^1%s^3) "
#define RS_RANDOM_ENTRY_COLOR2	"^3%s^3(^1%s^3) "
#define RS_RANDOM_ALL			"chat \"^1-> ^3maps^7:%s \""
#define RS_RANDOM_PHYSIC		"chat \"^1-> ^3%s maps^7:%s \""
#define RS_RANDOM_CTF			"chat \"^1-> ^3ctf maps^7:%s \""
#define RS_RANDOM_SECOND		"chat \"^1->%s \""

#define RS_RANDOM_ROWS			RS_DATA_RANDOM_MAX	// legacy MAX_LIMIT_LENGTH
#define RS_RANDOM_FIRST			5		// entries of the first chat line
#define RS_RANDOM_ENTRY			160		// one "^5<map>^3(<count>^3) " entry
#define RS_RANDOM_LINE			768		// one chat line, 5 entries
#define RS_RANDOM_PHYSIC_LEN	RS_CMDLIB_PHYSIC_LEN

typedef struct rs_random_s {
	int			physic;		// -1 = every physics
	int			mode;		// -1 = every mode of the physics
	int			limit;		// 1..RS_RANDOM_ROWS
	qboolean	ctf;		// legacy "ctf": every mode but run
	qboolean	failed;
	char		error[256];
	rs_reply_t	reply;
} rs_random_s;


/*
===============
RS_RandomEntry

Worker thread: appends one entry to the legacy two line answer.  The first five
entries go to the first "chat" command, the rest to the second one.
===============
*/
static qboolean RS_RandomEntry( rs_random_s *rnd, int index, const char *map, int count,
	char *first, int firstSize, char *second, int secondSize ) {
	char	name[RS_RANDOM_ENTRY];
	char	entry[RS_RANDOM_ENTRY];
	char	number[16];
	char	*line = ( index < RS_RANDOM_FIRST ) ? first : second;
	int		size = ( index < RS_RANDOM_FIRST ) ? firstSize : secondSize;

	RS_ChatEscape( map, name, sizeof( name ) );
	Com_sprintf( number, sizeof( number ), "%i", count );
	Com_sprintf( entry, sizeof( entry ), ( index & 1 ) ? RS_RANDOM_ENTRY_COLOR2 : RS_RANDOM_ENTRY_COLOR1,
		name, number );

	// SV_SendServerCommand() drops a client command above 1022 characters
	if ( (int)strlen( line ) + (int)strlen( entry ) + 1 > size ) {
		Q_strncpyz( rnd->error, "the result line of !random does not fit", sizeof( rnd->error ) );
		return qfalse;
	}
	Q_strcat( line, size, entry );
	return qtrue;
}


static void RS_RandomWork( rs_job_t *job ) {
	rs_random_s			*rnd = (rs_random_s *)RS_JobData( job );
	rs_maprandom_req_t	req;
	rs_maprandom_t		picked;
	rs_err_t			err;
	char				physic_string[RS_RANDOM_PHYSIC_LEN];
	char				first[RS_RANDOM_LINE];
	char				second[RS_RANDOM_LINE];
	int					i;

	RS_ReplyInit( &rnd->reply, qtrue );

	RS_PhysicModeString( rnd->physic > -1 ? rnd->physic : 0, rnd->mode, physic_string, sizeof( physic_string ) );

	req.physic = rnd->physic;
	req.mode = rnd->mode;
	req.ctf = rnd->ctf;
	req.limit = rnd->limit;
	if ( !RS_DataMapRandom( &req, &picked, &err ) ) {
		rnd->failed = qtrue;
		Q_strncpyz( rnd->error, err.text, sizeof( rnd->error ) );
		return;
	}

	// legacy prefixed every entry, the first line starts with a space
	Q_strncpyz( first, " ", sizeof( first ) );
	Q_strncpyz( second, " ", sizeof( second ) );

	for ( i = 0; i < picked.count; i++ ) {
		if ( !RS_RandomEntry( rnd, i, picked.row[i].map, picked.row[i].records, first, sizeof( first ), second, sizeof( second ) ) ) {
			rnd->failed = qtrue;
			return;
		}
	}

	if ( rnd->ctf ) {
		RS_ReplyAll( &rnd->reply, RS_RANDOM_CTF, picked.count > 0 ? first : " " );
	} else if ( rnd->physic > -1 ) {
		RS_ReplyAll( &rnd->reply, RS_RANDOM_PHYSIC, physic_string, picked.count > 0 ? first : " " );
	} else {
		RS_ReplyAll( &rnd->reply, RS_RANDOM_ALL, picked.count > 0 ? first : " " );
	}

	if ( strlen( second ) > 1 ) {
		RS_ReplyAll( &rnd->reply, RS_RANDOM_SECOND, second );
	}
}


static void RS_RandomDone( rs_job_t *job ) {
	rs_random_s	*rnd = (rs_random_s *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );
	RS_HeavyCommandFinished( RS_HEAVY_RANDOM );

	if ( rnd->failed ) {
		Com_Printf( "^1RecordSystem: !random query failed: %s^7\n", rnd->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &rnd->reply, clientNum );
}


/*
===============
RS_CmdRandom

!random [ctf] [vq3|cpm|vq3.N|cpm.N] [count]
===============
*/
void RS_CmdRandom( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_random_s		*rnd;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;
	int				map_mode;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	RS_InitCommonArgs( &args, -1, -1, RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( argv, argc, &args );

	map_mode = RS_CurrentMode();

	rnd = (rs_random_s *)calloc( 1, sizeof( *rnd ) );
	if ( rnd == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	rnd->physic = args.physic;
	rnd->mode = args.mode;
	rnd->limit = RS_RANDOM_FIRST;

	for ( i = 0; i < args.count; i++ ) {
		int count;

		if ( !Q_stricmp( args.arg[i], "ctf" ) ) {
			rnd->ctf = qtrue;
		}

		count = atoi( args.arg[i] );
		if ( count >= 1 ) {
			rnd->limit = ( count <= RS_RANDOM_ROWS ) ? count : RS_RANDOM_ROWS;
		}
	}

	// a server that runs a game mode has no run records: the legacy module fell
	// back to the ctf maps when the player did not name a ruleset
	if ( rnd->physic < 0 && map_mode > 0 ) {
		rnd->ctf = qtrue;
	}

	// !random always echoed its own command and always answered everybody
	RS_ChatEchoCommand( cl, firstArg );

	if ( !RS_HeavyCommandAllow( RS_HEAVY_RANDOM ) ) {
		free( rnd );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_RandomWork, RS_RandomDone );
	if ( job == NULL ) {
		free( rnd );
		RS_HeavyCommandFinished( RS_HEAVY_RANDOM );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, rnd, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_HeavyCommandFinished( RS_HEAVY_RANDOM );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
