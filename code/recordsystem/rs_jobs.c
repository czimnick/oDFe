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
// rs_jobs.c -- worker pool, job queue and completion queue

#include "rs_local.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

#define RS_JOBS_MAX		128
#define RS_LOG_MAX		64

// SV_SendServerCommand truncates around 1022 characters; keep a line short
// enough that the "print \"...\n\"" wrapper still fits.
#define RS_JOB_MAX_LINE	1000

struct rs_job_s {
	void		( *work )( rs_job_t * );
	void		( *done )( rs_job_t * );
	void		*data;
	void		( *freeData )( void * );
	int			clientNum;
	int			gen;
	int			session;
	qboolean	persistent;	// survives RS_JobsSessionReset (see RS_JobKeepAcrossSessions)
	char		*result;
	int			resultLen;
	int			resultSize;
	rs_job_t	*next;
};

typedef struct rs_worker_s {
	rs_thread_t	thread;
} rs_worker_t;

static rs_mutex_t	rs_jobs_mutex;
static rs_cond_t	rs_jobs_cond;
static qboolean		rs_jobs_mutex_ready;

static rs_job_t		*rs_job_queue[RS_JOBS_MAX];
static int			rs_job_head;
static int			rs_job_count;

static rs_job_t		*rs_job_completed;
static int			rs_job_active;	// dequeued and still inside work()
static int			rs_session;

static rs_worker_t	*rs_workers;
static int			rs_thread_count;
static qboolean		rs_jobs_running;
static qboolean		rs_jobs_stopping;

static char			*rs_log_ring[RS_LOG_MAX];
static int			rs_log_head;
static int			rs_log_count;

static void RS_JobFreeData( rs_job_t *job ) {
	if ( job->data == NULL ) {
		return;
	}
	if ( job->freeData != NULL ) {
		job->freeData( job->data );
	} else {
		free( job->data );
	}
	job->data = NULL;
	job->freeData = NULL;
}


static void RS_JobFree( rs_job_t *job ) {
	if ( job == NULL ) {
		return;
	}
	RS_JobFreeData( job );
	free( job->result );
	job->result = NULL;
	free( job );
}


rs_job_t *RS_JobNew( int clientNum, void ( *work )( rs_job_t * ), void ( *done )( rs_job_t * ) ) {
	rs_job_t *job;

	job = (rs_job_t *)calloc( 1, sizeof( *job ) );
	if ( job == NULL ) {
		return NULL;
	}
	job->clientNum = clientNum;
	job->work = work;
	job->done = done;
	return job;
}


void *RS_JobData( rs_job_t *job ) {
	return job != NULL ? job->data : NULL;
}


int RS_JobClientNum( rs_job_t *job ) {
	return job != NULL ? job->clientNum : -1;
}


void RS_JobKeepAcrossSessions( rs_job_t *job ) {
	if ( job != NULL ) {
		job->persistent = qtrue;
	}
}


void RS_JobSetData( rs_job_t *job, void *data, void ( *freeData )( void * ) ) {
	if ( job == NULL ) {
		return;
	}
	RS_JobFreeData( job );
	job->data = data;
	job->freeData = freeData;
}


void RS_JobPrintf( rs_job_t *job, const char *fmt, ... ) {
	char	line[1024];
	va_list	argptr;
	int		len;
	int		need;
	char	*grown;

	if ( job == NULL ) {
		return;
	}

	va_start( argptr, fmt );
	len = Q_vsnprintf( line, sizeof( line ), fmt, argptr );
	va_end( argptr );

	if ( len < 0 ) {
		return;
	}
	if ( len >= (int)sizeof( line ) ) {
		// vsnprintf returns the untruncated length
		len = (int)sizeof( line ) - 1;
	}

	need = job->resultLen + len + 2;
	if ( need > job->resultSize ) {
		int newSize = job->resultSize > 0 ? job->resultSize * 2 : 256;
		while ( newSize < need ) {
			newSize *= 2;
		}
		grown = (char *)realloc( job->result, newSize );
		if ( grown == NULL ) {
			return;
		}
		job->result = grown;
		job->resultSize = newSize;
	}

	memcpy( job->result + job->resultLen, line, len );
	job->resultLen += len;
	job->result[job->resultLen++] = '\n';
	job->result[job->resultLen] = '\0';
}


/*
===============
RS_Log

Worker side console output.  The ring is flushed by RS_JobsFrame() on the
main thread, so workers never touch Com_Printf.
===============
*/
void RS_Log( const char *fmt, ... ) {
	char	line[1024];
	char	*copy;
	va_list	argptr;
	int		len;

	va_start( argptr, fmt );
	len = Q_vsnprintf( line, sizeof( line ), fmt, argptr );
	va_end( argptr );

	if ( len < 0 || !rs_jobs_mutex_ready ) {
		return;
	}
	if ( len >= (int)sizeof( line ) ) {
		// vsnprintf returns the untruncated length
		len = (int)sizeof( line ) - 1;
	}

	copy = (char *)malloc( len + 1 );
	if ( copy == NULL ) {
		return;
	}
	memcpy( copy, line, len + 1 );

	RS_MutexLock( &rs_jobs_mutex );
	if ( rs_log_count == RS_LOG_MAX ) {
		free( rs_log_ring[rs_log_head] );
		rs_log_ring[rs_log_head] = NULL;
		rs_log_head = ( rs_log_head + 1 ) % RS_LOG_MAX;
		rs_log_count--;
	}
	rs_log_ring[( rs_log_head + rs_log_count ) % RS_LOG_MAX] = copy;
	rs_log_count++;
	RS_MutexUnlock( &rs_jobs_mutex );
}


static void RS_LogFlush( void ) {
	if ( !rs_jobs_mutex_ready ) {
		return;
	}

	for ( ;; ) {
		char *line;

		RS_MutexLock( &rs_jobs_mutex );
		if ( rs_log_count == 0 ) {
			RS_MutexUnlock( &rs_jobs_mutex );
			break;
		}
		line = rs_log_ring[rs_log_head];
		rs_log_ring[rs_log_head] = NULL;
		rs_log_head = ( rs_log_head + 1 ) % RS_LOG_MAX;
		rs_log_count--;
		RS_MutexUnlock( &rs_jobs_mutex );

		Com_Printf( "%s\n", line );
		free( line );
	}
}


/*
===============
RS_JobsWorker

Only job->work() runs here; everything else is queue bookkeeping with
malloc/free and the thread wrapper.
===============
*/
static void *RS_JobsWorker( void *arg ) {
	rs_job_t	*job;

	( void )arg;

	// the data layer owns the connection of this worker
	RS_DataThreadInit();

	for ( ;; ) {
		RS_MutexLock( &rs_jobs_mutex );
		while ( rs_job_count == 0 && !rs_jobs_stopping ) {
			RS_CondWait( &rs_jobs_cond, &rs_jobs_mutex );
		}
		if ( rs_jobs_stopping && rs_job_count == 0 ) {
			RS_MutexUnlock( &rs_jobs_mutex );
			break;
		}

		job = rs_job_queue[rs_job_head];
		rs_job_queue[rs_job_head] = NULL;
		rs_job_head = ( rs_job_head + 1 ) % RS_JOBS_MAX;
		rs_job_count--;
		rs_job_active++;
		RS_MutexUnlock( &rs_jobs_mutex );

		if ( job->work != NULL ) {
			job->work( job );
		}

		RS_MutexLock( &rs_jobs_mutex );
		rs_job_active--;
		job->next = rs_job_completed;
		rs_job_completed = job;
		RS_MutexUnlock( &rs_jobs_mutex );
	}

	RS_DataThreadEnd();
	return NULL;
}


/*
===============
RS_JobsInit / RS_JobsShutdown

Init starts the pool once per process, shutdown joins it on the way out of
the process.  Neither one is called from RS_Shutdown, which only ends the
current session.
===============
*/
qboolean RS_JobsInit( int threads ) {
	int i;
	int started = 0;

	if ( threads < 1 ) {
		threads = 1;
	}
	if ( threads > 8 ) {
		threads = 8;
	}

	if ( !rs_jobs_mutex_ready ) {
		RS_MutexInit( &rs_jobs_mutex );
		RS_CondInit( &rs_jobs_cond );
		rs_jobs_mutex_ready = qtrue;
	}

	if ( rs_jobs_running ) {
		return qtrue;
	}

	rs_job_head = 0;
	rs_job_count = 0;
	rs_job_active = 0;
	rs_job_completed = NULL;
	rs_jobs_stopping = qfalse;
	rs_session = 0;

	rs_workers = (rs_worker_t *)calloc( threads, sizeof( *rs_workers ) );
	if ( rs_workers == NULL ) {
		Com_Printf( "^1RecordSystem: cannot allocate worker threads^7\n" );
		return qfalse;
	}

	for ( i = 0; i < threads; i++ ) {
		if ( !RS_ThreadCreate( &rs_workers[i].thread, RS_JobsWorker, &rs_workers[i] ) ) {
			Com_Printf( "^1RecordSystem: cannot create worker thread %i^7\n", i );
			break;
		}
		started++;
	}

	rs_thread_count = started;
	rs_jobs_running = ( started > 0 ) ? qtrue : qfalse;
	return rs_jobs_running;
}


void RS_JobsShutdown( void ) {
	int i;
	int pending;

	if ( !rs_jobs_mutex_ready ) {
		return;
	}

	// drop the queue first, so the workers exit as soon as their current job
	// is done instead of draining everything that is still queued
	RS_MutexLock( &rs_jobs_mutex );
	while ( rs_job_count > 0 ) {
		rs_job_t *job = rs_job_queue[rs_job_head];
		rs_job_queue[rs_job_head] = NULL;
		rs_job_head = ( rs_job_head + 1 ) % RS_JOBS_MAX;
		rs_job_count--;
		RS_JobFree( job );
	}
	rs_jobs_stopping = qtrue;
	pending = rs_job_active;
	RS_CondBroadcast( &rs_jobs_cond );
	RS_MutexUnlock( &rs_jobs_mutex );

	if ( pending > 0 ) {
		Com_Printf( "RecordSystem: waiting for %i db job%s\n", pending, pending == 1 ? "" : "s" );
	}

	for ( i = 0; i < rs_thread_count; i++ ) {
		RS_ThreadJoin( &rs_workers[i].thread );
	}
	free( rs_workers );
	rs_workers = NULL;
	rs_thread_count = 0;
	rs_jobs_running = qfalse;
	rs_jobs_stopping = qfalse;

	RS_MutexLock( &rs_jobs_mutex );
	while ( rs_job_completed != NULL ) {
		rs_job_t *job = rs_job_completed;
		rs_job_completed = job->next;
		RS_JobFree( job );
	}
	RS_MutexUnlock( &rs_jobs_mutex );

	RS_LogFlush();
	RS_MutexDestroy( &rs_jobs_mutex );
	RS_CondDestroy( &rs_jobs_cond );
	rs_jobs_mutex_ready = qfalse;
}


/*
===============
RS_JobsSessionReset

Main thread, from RS_Shutdown: drop every queued and pending result and bump
the session so completions of jobs that are still running are discarded.
A persistent job (RS_JobKeepAcrossSessions) is neither dropped nor discarded.
===============
*/
void RS_JobsSessionReset( void ) {
	if ( !rs_jobs_mutex_ready ) {
		return;
	}

	RS_LogFlush();

	RS_MutexLock( &rs_jobs_mutex );
	rs_session++;

	// the queue keeps the persistent jobs, in their order
	{
		int pending = rs_job_count;

		while ( pending-- > 0 ) {
			rs_job_t *job = rs_job_queue[rs_job_head];
			rs_job_queue[rs_job_head] = NULL;
			rs_job_head = ( rs_job_head + 1 ) % RS_JOBS_MAX;
			rs_job_count--;
			if ( job->persistent ) {
				rs_job_queue[( rs_job_head + rs_job_count ) % RS_JOBS_MAX] = job;
				rs_job_count++;
			} else {
				RS_JobFree( job );
			}
		}
	}
	{
		rs_job_t *kept = NULL;

		while ( rs_job_completed != NULL ) {
			rs_job_t *job = rs_job_completed;
			rs_job_completed = job->next;
			if ( job->persistent ) {
				job->next = kept;
				kept = job;
			} else {
				RS_JobFree( job );
			}
		}
		rs_job_completed = kept;
	}
	RS_MutexUnlock( &rs_jobs_mutex );
}


/*
===============
RS_JobSubmit

Main thread: captures the client generation so a result for a slot that
disconnected or reconnected meanwhile can be dropped.
===============
*/
qboolean RS_JobSubmit( rs_job_t *job ) {
	if ( job == NULL ) {
		return qfalse;
	}

	if ( job->clientNum < -1 || job->clientNum >= MAX_CLIENTS ) {
		RS_JobFree( job );
		return qfalse;
	}

	if ( job->clientNum >= 0 ) {
		job->gen = RS_ClientGen( job->clientNum );
	}

	if ( !rs_jobs_mutex_ready ) {
		RS_JobFree( job );
		return qfalse;
	}

	RS_MutexLock( &rs_jobs_mutex );
	if ( !rs_jobs_running || rs_jobs_stopping || rs_job_count >= RS_JOBS_MAX ) {
		RS_MutexUnlock( &rs_jobs_mutex );
		RS_JobFree( job );
		return qfalse;
	}

	job->session = rs_session;
	rs_job_queue[( rs_job_head + rs_job_count ) % RS_JOBS_MAX] = job;
	rs_job_count++;
	RS_CondSignal( &rs_jobs_cond );
	RS_MutexUnlock( &rs_jobs_mutex );

	return qtrue;
}


static const char *RS_JobCleanLine( const char *in, char *out, int outsize ) {
	int i = 0;

	while ( *in != '\0' && i < outsize - 1 ) {
		char c = *in++;
		// keep the reliable "print" command intact
		if ( c == '"' ) {
			c = '\'';
		}
		out[i++] = c;
	}
	out[i] = '\0';
	return out;
}


static void RS_JobDefaultDone( rs_job_t *job ) {
	char	line[RS_JOB_MAX_LINE];
	char	safe[RS_JOB_MAX_LINE];
	char	*p;

	if ( job->result == NULL ) {
		return;
	}

	p = job->result;
	while ( *p != '\0' ) {
		char *end = strchr( p, '\n' );
		int len;

		if ( end != NULL ) {
			len = (int)( end - p );
			*end = '\0';
		} else {
			len = (int)strlen( p );
		}
		if ( len >= (int)sizeof( line ) ) {
			len = (int)sizeof( line ) - 1;
		}
		memcpy( line, p, len );
		line[len] = '\0';

		if ( job->clientNum >= 0 && job->clientNum < sv.maxclients ) {
			SV_SendServerCommand( svs.clients + job->clientNum, "print \"%s\n\"", RS_JobCleanLine( line, safe, sizeof( safe ) ) );
		} else {
			Com_Printf( "%s\n", line );
		}

		if ( end == NULL ) {
			break;
		}
		p = end + 1;
	}
}


/*
===============
RS_JobsFrame

Main thread, every frame: flush worker log lines and deliver completions.
===============
*/
void RS_JobsFrame( void ) {
	rs_job_t *list;

	if ( !rs_jobs_mutex_ready ) {
		return;
	}

	RS_LogFlush();

	RS_MutexLock( &rs_jobs_mutex );
	list = rs_job_completed;
	rs_job_completed = NULL;
	RS_MutexUnlock( &rs_jobs_mutex );

	while ( list != NULL ) {
		rs_job_t *job = list;
		int session = job->session;

		list = job->next;
		job->next = NULL;

		if ( session != rs_session && !job->persistent ) {
			// result of a previous session
			RS_JobFree( job );
			continue;
		}
		if ( job->clientNum >= 0 && RS_ClientGen( job->clientNum ) != job->gen ) {
			// slot disconnected or reconnected while the job was running
			RS_JobFree( job );
			continue;
		}

		if ( job->done != NULL ) {
			job->done( job );
		} else {
			RS_JobDefaultDone( job );
		}
		RS_JobFree( job );
	}

	// the record queue hands out its next delivery once the results are in
	RS_RecordFrame();
}


int RS_JobsQueued( void ) {
	int count;

	if ( !rs_jobs_mutex_ready ) {
		return 0;
	}
	RS_MutexLock( &rs_jobs_mutex );
	count = rs_job_count;
	RS_MutexUnlock( &rs_jobs_mutex );
	return count;
}


int RS_JobsThreadCount( void ) {
	return rs_thread_count;
}

#endif // USE_RECORDSYSTEM && DEDICATED
