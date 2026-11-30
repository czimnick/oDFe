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
// rs_record_queue.c -- see rs_record_queue.h

#include "rs_local.h"
#include "rs_record_queue.h"

#include <string.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

void RS_RecordQueueInit( rs_record_queue_t *q ) {
	memset( q, 0, sizeof( *q ) );
}


static rs_record_entry_t *RS_RecordQueueAt( rs_record_queue_t *q, int index ) {
	return &q->entry[( q->head + index ) % RS_RECORD_QUEUE_MAX];
}


// removes the entry at the position <index> counted from the head, the order
// of the others is kept
static void RS_RecordQueueRemove( rs_record_queue_t *q, int index ) {
	int i;

	for ( i = index; i < q->count - 1; i++ ) {
		*RS_RecordQueueAt( q, i ) = *RS_RecordQueueAt( q, i + 1 );
	}
	q->count--;
	if ( q->count == 0 ) {
		q->head = 0;
	}
}


static int RS_RecordQueueFind( rs_record_queue_t *q, const char *id ) {
	int i;

	for ( i = 0; i < q->count; i++ ) {
		if ( !strcmp( RS_RecordQueueAt( q, i )->id, id ) ) {
			return i;
		}
	}
	return -1;
}


rs_record_push_t RS_RecordQueuePush( rs_record_queue_t *q, const rs_record_t *rec, const char *id, int nowMs ) {
	rs_record_push_t	result = RS_RECORD_PUSH_QUEUED;
	rs_record_entry_t	*entry;

	if ( RS_RecordQueueFind( q, id ) >= 0 ) {
		return RS_RECORD_PUSH_DUPLICATE;
	}

	if ( q->count >= RS_RECORD_QUEUE_MAX ) {
		// the oldest waiting entry goes; the head is skipped while it is being
		// delivered, a worker holds a copy and its result must find the entry
		int victim = RS_RecordQueueAt( q, 0 )->inFlight ? 1 : 0;

		RS_RecordQueueRemove( q, victim );
		q->stats.dropped++;
		result = RS_RECORD_PUSH_DROPPED_OLDEST;
	}

	entry = RS_RecordQueueAt( q, q->count );
	memset( entry, 0, sizeof( *entry ) );
	entry->rec = *rec;
	entry->createdMs = nowMs;
	Q_strncpyz( entry->id, id, sizeof( entry->id ) );
	q->count++;
	q->stats.queued = q->count;
	return result;
}


const rs_record_entry_t *RS_RecordQueueNext( rs_record_queue_t *q, int nowMs ) {
	rs_record_entry_t *head;

	if ( q->count == 0 ) {
		return NULL;
	}
	head = RS_RecordQueueAt( q, 0 );
	if ( head->inFlight || (int)( (unsigned)nowMs - (unsigned)head->nextAttemptMs ) < 0 ) {
		return NULL;
	}
	head->inFlight = qtrue;
	return head;
}


int RS_RecordRetryDelayMs( int attempts ) {
	int delay = RS_RECORD_RETRY_BASE_MS;
	int i;

	for ( i = 1; i < attempts && delay < RS_RECORD_RETRY_MAX_MS; i++ ) {
		delay *= 2;
	}
	return delay < RS_RECORD_RETRY_MAX_MS ? delay : RS_RECORD_RETRY_MAX_MS;
}


int RS_RecordRetryDelayJitterMs( int attempts, unsigned int rnd ) {
	int delay = RS_RecordRetryDelayMs( attempts );

	return delay - (int)( rnd % (unsigned int)( delay / 4 + 1 ) );
}


static void RS_RecordQueueBackoff( rs_record_entry_t *entry, int nowMs, unsigned int rnd ) {
	entry->inFlight = qfalse;
	entry->attempts++;
	// unsigned: Sys_Milliseconds() wraps and the due test compares differences
	entry->nextAttemptMs = (int)( (unsigned)nowMs + (unsigned)RS_RecordRetryDelayJitterMs( entry->attempts, rnd ) );
}


int RS_RecordQueueAgeSeconds( const rs_record_entry_t *entry, int nowMs ) {
	int ms = (int)( (unsigned)nowMs - (unsigned)entry->createdMs );

	return ms > 0 ? ms / 1000 : 0;
}


qboolean RS_RecordQueueResult( rs_record_queue_t *q, const char *id, rs_errcode_t code, int nowMs ) {
	return RS_RecordQueueResultEx( q, id, code, qfalse, nowMs, 0 );
}


qboolean RS_RecordQueueResultEx( rs_record_queue_t *q, const char *id, rs_errcode_t code, qboolean limited,
	int nowMs, unsigned int rnd ) {
	int index = RS_RecordQueueFind( q, id );

	if ( index < 0 ) {
		return qfalse;
	}

	if ( code == RS_ERR_NONE ) {
		RS_RecordQueueRemove( q, index );
		q->stats.delivered++;
	} else if ( code == RS_ERR_UNAVAILABLE ) {
		rs_record_entry_t *entry = RS_RecordQueueAt( q, index );

		if ( limited ) {
			entry->limitedFailures++;
		}
		if ( entry->limitedFailures >= RS_RECORD_RETRY_LIMIT ) {
			// the API server keeps answering 429 or 5xx for this record: give it up
			RS_RecordQueueRemove( q, index );
			q->stats.rejected++;
		} else {
			RS_RecordQueueBackoff( entry, nowMs, rnd );
			q->stats.retries++;
		}
	} else {
		RS_RecordQueueRemove( q, index );
		q->stats.rejected++;
	}
	q->stats.queued = q->count;
	return qtrue;
}


void RS_RecordQueueDeferred( rs_record_queue_t *q, const char *id, int nowMs ) {
	int index = RS_RecordQueueFind( q, id );

	if ( index >= 0 ) {
		RS_RecordQueueBackoff( RS_RecordQueueAt( q, index ), nowMs, 0 );
	}
}


void RS_RecordQueueGetStats( const rs_record_queue_t *q, rs_record_queue_stats_t *out ) {
	*out = q->stats;
	out->queued = q->count;
}


void RS_RecordIdFromBytes( const byte bytes[16], char out[RS_DATA_RECORD_ID_LEN] ) {
	static const char hex[] = "0123456789abcdef";
	int i;

	for ( i = 0; i < 16; i++ ) {
		out[i * 2] = hex[bytes[i] >> 4];
		out[i * 2 + 1] = hex[bytes[i] & 15];
	}
	out[32] = '\0';
}

#endif // USE_RECORDSYSTEM && DEDICATED
