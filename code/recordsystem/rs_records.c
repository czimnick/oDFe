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
// rs_records.c -- ClientTimerStop parser and the delivery of the records
//
// A record is not written to the data layer directly: it is queued in the
// bounded retry queue of rs_record_queue.c and delivered one at a time through
// RS_DataSubmitRecord().  An outage of the data layer (RS_ERR_UNAVAILABLE) keeps
// the record queued and it is retried with backoff.

#include "rs_local.h"
#include "rs_record_queue.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// The Defrag QVM prints one line through G_PRINT:
//
//   ClientTimerStop: <clientNum> <mstime> <map> <name> <gametype> <promode>
//                    <mode> <interference> <obs_enabled> <defrag_version> <date>
//
// The trailing date is not used, it is not even parsed.
#define RS_RECORD_TOKENS	11
#define RS_RECORD_TOKEN_LEN	128
#define RS_RECORD_NAME_LEN	RS_DATA_RECORD_NAME_LEN

// exact message of rs_records.c
#define RS_RECORD_NOT_LOGGEDIN	"chat \"^7%s^2, you are ^1NOT^2 logged in!^7\""

// The records that wait for delivery.  Main thread only; the all zero state of
// a static is a valid empty queue.
static rs_record_queue_t	rs_record_queue;

// the data of one delivery job: a copy of the head of the queue
typedef struct rs_recordjob_s {
	rs_record_t			rec;
	char				id[RS_DATA_RECORD_ID_LEN];
	qboolean			saved;
	rs_err_t			err;
	rs_record_result_t	result;		// the announcements of the data side
} rs_recordjob_t;


/*
===============
RS_RecordWork

Worker thread: the data layer stores the record (the legacy
record insert, now done by the data layer).
===============
*/
static void RS_RecordWork( rs_job_t *job ) {
	rs_recordjob_t	*rj = (rs_recordjob_t *)RS_JobData( job );

	rj->saved = RS_DataSubmitRecord( &rj->rec, rj->id, &rj->result, &rj->err );
	if ( !rj->saved && rj->err.code == RS_ERR_NONE ) {
		RS_ErrSet( &rj->err, RS_ERR_INTERNAL, "the data layer failed without a reason" );
	}
}


static void RS_RecordDone( rs_job_t *job );


/*
===============
RS_RecordPump

Main thread: hand the head of the queue to a worker when it is due.  One record
is in flight at a time, so the order of the records is the order they were
queued in.
===============
*/
static void RS_RecordPump( void ) {
	const rs_record_entry_t	*entry;
	rs_recordjob_t			*rj;
	rs_job_t				*job;
	int						now = Sys_Milliseconds();

	entry = RS_RecordQueueNext( &rs_record_queue, now );
	if ( entry == NULL ) {
		return;
	}

	rj = (rs_recordjob_t *)calloc( 1, sizeof( *rj ) );
	if ( rj == NULL ) {
		RS_RecordQueueDeferred( &rs_record_queue, entry->id, now );
		return;
	}
	rj->rec = entry->rec;
	// how long the record waited: the API stores the time of the run, not of the delivery
	rj->rec.age_seconds = RS_RecordQueueAgeSeconds( entry, now );
	Q_strncpyz( rj->id, entry->id, sizeof( rj->id ) );

	// not bound to the player (he may be gone), and the result must arrive even
	// when the map changes while the record is on its way
	job = RS_JobNew( -1, RS_RecordWork, RS_RecordDone );
	if ( job == NULL ) {
		RS_RecordQueueDeferred( &rs_record_queue, rj->id, now );
		free( rj );
		return;
	}
	RS_JobKeepAcrossSessions( job );
	RS_JobSetData( job, rj, NULL );

	if ( !RS_JobSubmit( job ) ) {
		// the job and its data are freed; the record stays queued
		if ( entry->attempts == 0 ) {
			Com_Printf( "^1RecordSystem: no worker for the record, it stays queued^7\n" );
		}
		RS_RecordQueueDeferred( &rs_record_queue, entry->id, now );
	}
}


/*
===============
RS_RecordFrame

Main thread, every frame (RS_JobsFrame, after the results of the workers are
in): the next delivery, or the retry of a record whose backoff is over.
===============
*/
void RS_RecordFrame( void ) {
	RS_RecordPump();
}


/*
===============
RS_RecordStats

For rs_status.
===============
*/
void RS_RecordStats( rs_record_queue_stats_t *stats ) {
	RS_RecordQueueGetStats( &rs_record_queue, stats );
}


/*
===============
RS_RecordRandom

Jitter for the retry backoff: not a secret, but not the same on every server
(servers of an outage must not retry in step).
===============
*/
static unsigned int RS_RecordRandom( void ) {
	unsigned int	value = 0;

	if ( !Sys_RandomBytes( (byte *)&value, sizeof( value ) ) ) {
		value = (unsigned int)Sys_Milliseconds() * 2654435761u;
	}
	return value;
}


/*
===============
RS_RecordDone

The HTTP backend returns the announcement lines of a stored record (rank, new
record, improvement); they are said to everybody here, exactly like rs_say.
===============
*/
static void RS_RecordDone( rs_job_t *job ) {
	rs_recordjob_t		*rj = (rs_recordjob_t *)RS_JobData( job );
	const rs_record_t	*rec = &rj->rec;
	int					rejectedBefore = rs_record_queue.stats.rejected;
	qboolean			gaveUp;
	int					i;

	RS_RecordQueueResultEx( &rs_record_queue, rj->id, rj->saved ? RS_ERR_NONE : rj->err.code, rj->err.limited,
		Sys_Milliseconds(), RS_RecordRandom() );
	// an UNAVAILABLE answer of the API that reached the retry limit is dropped
	gaveUp = ( !rj->saved && rj->err.code == RS_ERR_UNAVAILABLE && rs_record_queue.stats.rejected != rejectedBefore ) ? qtrue : qfalse;

	if ( rj->saved ) {
		Com_Printf( "^1RECORD^7: \"%s^7\" \"%s\" plNum:%i Time:%i Mode:%i Physic:%i saved. (^1THREAD^7)\n",
			rec->name, rec->map, rec->clientNum, rec->mstime, rec->mode, rec->physic );
		for ( i = 0; i < rj->result.count && i < RS_DATA_ANNOUNCE_MAX; i++ ) {
			RS_SayAnnouncement( rj->result.line[i] );
		}
	} else if ( rj->err.code == RS_ERR_UNAVAILABLE && !gaveUp ) {
		// the record stays queued and is retried
		Com_Printf( "^1RECORD^7: \"%s^7\" \"%s\" plNum:%i Time:%i Mode:%i Physic:%i ^1not saved^7, will retry: %s\n",
			rec->name, rec->map, rec->clientNum, rec->mstime, rec->mode, rec->physic, rj->err.text );
	} else if ( gaveUp ) {
		Com_Printf( "^1RECORD^7: \"%s^7\" \"%s\" plNum:%i Time:%i Mode:%i Physic:%i ^1not saved^7, given up after %i attempts: %s\n",
			rec->name, rec->map, rec->clientNum, rec->mstime, rec->mode, rec->physic, RS_RECORD_RETRY_LIMIT, rj->err.text );
	} else {
		// the legacy code did not check the result and printed
		// "saved" unconditionally
		Com_Printf( "^1RECORD^7: \"%s^7\" \"%s\" plNum:%i Time:%i Mode:%i Physic:%i ^1not saved^7: %s\n",
			rec->name, rec->map, rec->clientNum, rec->mstime, rec->mode, rec->physic, rj->err.text );
	}
}


/*
===============
RS_RecordSettings
===============

Legacy conditions for a record run.  The engine cvars are read on the main
thread; a wrong setting broadcasts the same warnings as rs_records.c.
===============
*/
static qboolean RS_RecordSettings( void ) {
	if ( Cvar_VariableIntegerValue( "df_mp_interferenceOff" ) != 3 ||
		Cvar_VariableIntegerValue( "pmove_msec" ) != 8 ||
		Cvar_VariableIntegerValue( "pmove_fixed" ) != 1 ||
		Cvar_VariableIntegerValue( "timescale" ) != 1 ||
		Cvar_VariableIntegerValue( "g_speed" ) != 320 ||
		Cvar_VariableIntegerValue( "g_gravity" ) != 800 ||
		Cvar_VariableIntegerValue( "g_knockback" ) != 1000 ) {

		SV_SendServerCommand( NULL, "chat \"^1[^3mDd^1]^7 ----- Recordsystem ^1disabled^7 -----\"" );
		SV_SendServerCommand( NULL, "chat \"^1[^3mDd^1]^7 ----- CHECK SERVER SETTINGS -----\"" );
		SV_SendServerCommand( NULL, "chat \"^1[^3mDd^1]^7 pmove_msec=8, pmove_fixed=1, timescale=1\"" );
		SV_SendServerCommand( NULL, "chat \"^1[^3mDd^1]^7 g_speed=320, g_gravity=800, g_knockback=1000\"" );
		SV_SendServerCommand( NULL, "chat \"^1[^3mDd^1]^7 df_mp_interferenceOff=3, sv_cheats=0\"" );
		return qfalse;
	}

	return qtrue;
}


/*
===============
RS_RecordTokenize

Splits one G_PRINT line.  The line is cut at the first newline first, so
COM_ParseExt never stops on a line break: an empty quoted token ("") is a real
token and only the end of the string ends the list.
===============
*/
static int RS_RecordTokenize( const char *text, char tokens[RS_RECORD_TOKENS][RS_RECORD_TOKEN_LEN] ) {
	char		line[1024];
	const char	*p = line;
	int			len;
	int			i;

	len = 0;
	while ( text[len] != '\0' && text[len] != '\n' && text[len] != '\r' &&
		len < (int)sizeof( line ) - 1 ) {
		len++;
	}
	memcpy( line, text, len );
	line[len] = '\0';

	for ( i = 0; i < RS_RECORD_TOKENS; i++ ) {
		const char *token;

		// do not use Cmd_TokenizeString here: it would overwrite the argv of
		// the game command that is currently being executed
		token = COM_ParseExt( &p, qfalse );
		if ( token[0] == '\0' && p == NULL ) {
			break;
		}
		Q_strncpyz( tokens[i], token, RS_RECORD_TOKEN_LEN );
	}

	return i;
}


/*
===============
RS_RecordInteger

A real timer line carries a plain non-negative integer for the client number
and the mstime.  Reject anything else so a malformed line cannot be parsed as
a record.
===============
*/
static qboolean RS_RecordInteger( const char *token ) {
	if ( token[0] == '\0' ) {
		return qfalse;
	}
	while ( *token != '\0' ) {
		if ( *token < '0' || *token > '9' ) {
			return qfalse;
		}
		token++;
	}
	return qtrue;
}


/*
===============
RS_GamePrint

Hooked into sv_game.c G_PRINT.  Looks for the record line and turns it into a
record job.  Everything that the job needs is copied here, on the main thread.
===============
*/
void RS_GamePrint( const char *text ) {
	char			tokens[RS_RECORD_TOKENS][RS_RECORD_TOKEN_LEN];
	rs_record_t		*rec;
	rs_client_t		*rscl;
	client_t		*cl;
	byte			idBytes[16];
	char			id[RS_DATA_RECORD_ID_LEN];
	int				count;
	int				clientNum;

	if ( text == NULL || strncmp( text, "ClientTimerStop:", 16 ) != 0 ) {
		return;
	}
	if ( rs_game_command_active ) {
		// the game echoes the client command chat here, a player that names
		// itself "ClientTimerStop: ..." would forge a record line
		return;
	}
	if ( rs_cvars.enable == NULL || rs_cvars.mode == NULL ) {
		return;
	}
	if ( rs_cvars.mode->integer != RS_MODE_RUN ) {
		return;
	}

	count = RS_RecordTokenize( text, tokens );
	if ( count < 3 ) {
		return;
	}
	if ( strcmp( tokens[0], "ClientTimerStop:" ) != 0 ) {
		// the prefix check above also matches "ClientTimerStop:^7..."
		return;
	}
	if ( !RS_RecordInteger( tokens[1] ) ) {
		Com_Printf( "^1RecordSystem: invalid clientNum token '%s', dropping record^7\n", tokens[1] );
		return;
	}
	if ( !RS_RecordInteger( tokens[2] ) ) {
		Com_Printf( "^1RecordSystem: invalid mstime token '%s', dropping record^7\n", tokens[2] );
		return;
	}

	clientNum = atoi( tokens[1] );
	if ( svs.clients == NULL || clientNum < 0 || clientNum >= sv.maxclients ) {
		Com_Printf( "^1RecordSystem: invalid clientNum %i, dropping record^7\n", clientNum );
		return;
	}

	rec = (rs_record_t *)calloc( 1, sizeof( *rec ) );
	if ( rec == NULL ) {
		Com_Printf( "^1RecordSystem: out of memory, dropping record^7\n" );
		return;
	}

	rec->clientNum = clientNum;
	rec->mstime = atoi( tokens[2] );
	if ( count > 3 ) {
		Q_strncpyz( rec->map, tokens[3], sizeof( rec->map ) );
	}
	if ( count > 4 ) {
		// colored name as printed by the game, cut to 59 bytes like legacy
		Q_strncpyz( rec->name, tokens[4], sizeof( rec->name ) );
	}
	rec->physic = ( count > 6 ) ? atoi( tokens[6] ) : 0;
	rec->mode = ( count > 7 ) ? atoi( tokens[7] ) : 0;
	rec->defrag_version = ( count > 10 ) ? atoi( tokens[10] ) : 0;

	if ( svs.clients[clientNum].state < CS_ACTIVE ) {
		Com_Printf( "^1RecordSystem: clientNum %i is not in the game, dropping record^7\n", clientNum );
		free( rec );
		return;
	}

	// legacy order: rs_mode, rs_enable, server settings
	if ( !rs_cvars.enable->integer ) {
		Com_Printf( "^1Recordsystem disabled...^7\n" );
		Com_Printf( "^1RECORD^7: \"%s^7\" \"%s\" Time:%i Mode:%i Physic:%i ^1ignored^7. (^1THREAD^7)\n",
			rec->name, rec->map, rec->mstime, rec->mode, rec->physic );
		SV_SendServerCommand( NULL, "chat \"^1[^3mDd^1]^5 Recordsystem disabled^7\"" );
		free( rec );
		return;
	}
	if ( !RS_Enabled() ) {
		// no server id, nothing to submit to
		free( rec );
		return;
	}
	if ( RS_JobsThreadCount() == 0 ) {
		// rs_enable was switched on at runtime, but the pool was never created
		Com_Printf( "^1RecordSystem: worker pool is not running, dropping record^7\n" );
		free( rec );
		return;
	}
	if ( !RS_RecordSettings() ) {
		free( rec );
		return;
	}

	rscl = RS_Client( clientNum );
	cl = svs.clients + clientNum;
	rec->server_id = RS_ServerId();
	rec->userid = rscl->userid;
	Q_strncpyz( rec->userinfo, cl->userinfo, sizeof( rec->userinfo ) );

	if ( rec->userid == 0 ) {
		SV_SendServerCommand( cl, RS_RECORD_NOT_LOGGEDIN, rec->name );
		free( rec );
		return;
	}

	// the id makes a retry safe: the data layer never stores one id twice
	if ( !Sys_RandomBytes( idBytes, sizeof( idBytes ) ) ) {
		Com_Printf( "^1RecordSystem: no system random bytes, dropping record^7\n" );
		free( rec );
		return;
	}
	RS_RecordIdFromBytes( idBytes, id );

	if ( RS_RecordQueuePush( &rs_record_queue, rec, id, Sys_Milliseconds() ) == RS_RECORD_PUSH_DROPPED_OLDEST ) {
		Com_Printf( "^1RecordSystem: record queue full (%i), dropped the oldest waiting record^7\n", RS_RECORD_QUEUE_MAX );
	}
	free( rec );

	RS_RecordPump();
}

#endif // USE_RECORDSYSTEM && DEDICATED
