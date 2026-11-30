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
// rs_jobs.h -- worker pool, job queue and completion queue

#ifndef RS_JOBS_H
#define RS_JOBS_H

#include "../qcommon/q_shared.h"

typedef struct rs_job_s rs_job_t;

// Main thread: create a job for clientNum (-1 = not bound to a client).
// work() runs on a worker thread and must not call any engine function.
// done() runs on the main thread from RS_JobsFrame(); a NULL done sends the
// result lines to the client (or console for clientNum -1).
// data is owned by the job and released after done().
rs_job_t *RS_JobNew( int clientNum, void ( *work )( rs_job_t * ), void ( *done )( rs_job_t * ) );
void *RS_JobData( rs_job_t *job );
int RS_JobClientNum( rs_job_t *job );
// replaces the previous data, which is released right away.  A NULL freeData
// means the data is a single allocation owned by free().
void RS_JobSetData( rs_job_t *job, void *data, void ( *freeData )( void * ) );

// Main thread, before RS_JobSubmit: the job outlives the session (map change):
// it is not dropped from the queue, and done() runs even when the session or the
// client slot changed meanwhile.  For jobs whose result must always arrive
// (the record delivery), use it with clientNum -1.
void RS_JobKeepAcrossSessions( rs_job_t *job );

// worker side: append one result line
void RS_JobPrintf( rs_job_t *job, const char *fmt, ... ) FORMAT_PRINTF( 2, 3 );

// main thread: capture the client generation and queue the job.
// qfalse means the queue is full or the pool is stopped; the job is freed.
qboolean RS_JobSubmit( rs_job_t *job );

// worker side (also usable from the main thread): append a console line to
// the locked log ring, flushed by RS_JobsFrame()
void RS_Log( const char *fmt, ... ) FORMAT_PRINTF( 1, 2 );

// main thread
qboolean RS_JobsInit( int threads );
void RS_JobsShutdown( void );		// process exit: stop and join the workers
void RS_JobsSessionReset( void );	// end of session: drop queued and pending jobs
void RS_JobsFrame( void );			// drain completions, flush the log ring
int RS_JobsQueued( void );
int RS_JobsThreadCount( void );

#endif // RS_JOBS_H
