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
// rs_record_queue.h -- the bounded in-memory queue of records that are not
// delivered yet
//
// Pure logic: no engine, no threads, no clock of its own (the caller passes the
// time in milliseconds), so it is unit tested without a server.  It lives on
// the main thread; only the delivery of one record (RS_DataSubmitRecord) runs
// on a worker.
//
// Rules:
//  * Strict ordering: records are delivered one at a time, oldest first.  The
//    head is handed out by RS_RecordQueueNext() and stays "in flight" until the
//    result arrives, so a later record never overtakes an earlier one.
//  * Bounded: RS_RECORD_QUEUE_MAX entries.  When the queue is full the OLDEST
//    waiting entry is dropped to make room (an entry that is in flight is never
//    dropped): during a long outage the newest times are the most useful ones
//    and the oldest have waited longest, so the queue keeps a window of the
//    latest records.  The drop is counted.
//  * Retry only on RS_ERR_UNAVAILABLE, with exponential backoff (5 s, 10 s,
//    20 s .. capped at 5 minutes) and a little jitter, so the servers of an
//    API outage do not retry in step.  A connection error or timeout is
//    retried without limit (the queue is bounded, the oldest record is dropped
//    when it is full); an answer of the API server that is UNAVAILABLE
//    (rs_err_t.limited: 429 or 5xx) is given up after RS_RECORD_RETRY_LIMIT
//    attempts, so a poison record cannot block the queue head for ever.  Every
//    other error code is final: the record is removed and counted as rejected
//    (a BAD_REQUEST or DENIED record would be rejected again, and one poisoned
//    record must not block all behind it).
//  * Dedupe: pushing an id that is already queued does nothing, so a record
//    handed over twice is delivered once.  The id is also what the backend
//    sends, so a retry after a lost answer never stores a record twice.
//  * The queue is lost on process restart (decided, no persistence).

#ifndef RS_RECORD_QUEUE_H
#define RS_RECORD_QUEUE_H

#include "rs_data.h"

#define RS_RECORD_QUEUE_MAX			256
#define RS_RECORD_RETRY_BASE_MS		5000
#define RS_RECORD_RETRY_MAX_MS		300000
// attempts for a record whose delivery fails with an answer of the API server (429, 5xx)
#define RS_RECORD_RETRY_LIMIT		10

typedef struct rs_record_entry_s {
	rs_record_t	rec;
	char		id[RS_DATA_RECORD_ID_LEN];
	int			attempts;		// failed deliveries so far
	int			limitedFailures;	// of them: answers of the API (rs_err_t.limited)
	int			createdMs;		// when the record was queued, for age_seconds
	int			nextAttemptMs;	// not before this time
	qboolean	inFlight;
} rs_record_entry_t;

typedef struct rs_record_queue_stats_s {
	int		queued;			// waiting for delivery now (including the one in flight)
	int		dropped;		// removed because the queue was full
	int		delivered;		// stored by the backend
	int		rejected;		// refused for good (any error but UNAVAILABLE, or given up after the retry limit)
	int		retries;		// deliveries that failed with UNAVAILABLE
} rs_record_queue_stats_t;

typedef struct rs_record_queue_s {
	rs_record_entry_t	entry[RS_RECORD_QUEUE_MAX];
	int					head;		// index of the oldest entry
	int					count;
	rs_record_queue_stats_t	stats;
} rs_record_queue_t;

typedef enum {
	RS_RECORD_PUSH_QUEUED = 0,
	RS_RECORD_PUSH_DUPLICATE,	// the id is queued already, nothing changed
	RS_RECORD_PUSH_DROPPED_OLDEST	// queued, and the oldest waiting entry was dropped for it
} rs_record_push_t;

void RS_RecordQueueInit( rs_record_queue_t *q );

// appends the record, due immediately; nowMs is the time it was queued
rs_record_push_t RS_RecordQueuePush( rs_record_queue_t *q, const rs_record_t *rec, const char *id, int nowMs );

// The record to deliver now: the head, when it is not in flight and its backoff
// is over.  It is marked in flight; the pointer stays valid until the next
// push/result call.  NULL when there is nothing to do.
const rs_record_entry_t *RS_RecordQueueNext( rs_record_queue_t *q, int nowMs );

// The outcome of the delivery of the in-flight record <id>.  OK removes it
// (delivered), UNAVAILABLE keeps it at the head with the next backoff, anything
// else removes it (rejected).  An unknown id is ignored (qfalse).
qboolean RS_RecordQueueResult( rs_record_queue_t *q, const char *id, rs_errcode_t code, int nowMs );
// the same with what the data layer knows: limited (rs_err_t.limited) counts an
// UNAVAILABLE answer against RS_RECORD_RETRY_LIMIT, rnd feeds the jitter of the
// backoff (0 = none).  A record that reached the limit is removed and counted as rejected.
qboolean RS_RecordQueueResultEx( rs_record_queue_t *q, const char *id, rs_errcode_t code, qboolean limited,
	int nowMs, unsigned int rnd );
// seconds the record has been queued at nowMs
int RS_RecordQueueAgeSeconds( const rs_record_entry_t *entry, int nowMs );

// the delivery could not even be started (no worker, job queue full): the
// record stays at the head and waits for its backoff like an UNAVAILABLE answer
void RS_RecordQueueDeferred( rs_record_queue_t *q, const char *id, int nowMs );

void RS_RecordQueueGetStats( const rs_record_queue_t *q, rs_record_queue_stats_t *out );

// the delay after <attempts> failed deliveries: 5 s, doubled per attempt up to
// 5 minutes; rnd takes up to a quarter off (jitter, 0 = none), so the delay is
// never above the nominal one
int RS_RecordRetryDelayMs( int attempts );
int RS_RecordRetryDelayJitterMs( int attempts, unsigned int rnd );

// 128 bit id as 32 lower case hex characters from 16 random bytes
void RS_RecordIdFromBytes( const byte bytes[16], char out[RS_DATA_RECORD_ID_LEN] );

#endif // RS_RECORD_QUEUE_H
