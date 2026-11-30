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
// test_record_queue.c -- unit test of the record delivery queue
// (rs_record_queue.c): ordering, bounded size with drop-oldest, retry with
// exponential backoff on RS_ERR_UNAVAILABLE only, dedupe by idempotency id and
// the counters.  No engine and no backend; the clock is a parameter.
// It is built by tests/unit/run_unit.sh.

#include "../../code/recordsystem/rs_local.h"
#include "../../code/recordsystem/rs_record_queue.h"

#include "stubs.h"

#include <stdio.h>
#include <string.h>

static int tests_run;
static int tests_failed;

#define CHECK( condition ) do { \
	tests_run++; \
	if ( !( condition ) ) { \
		tests_failed++; \
		printf( "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
	} \
} while ( 0 )

#define CHECK_INT( actual, wanted ) do { \
	int check_actual = ( actual ); \
	int check_wanted = ( wanted ); \
	tests_run++; \
	if ( check_actual != check_wanted ) { \
		tests_failed++; \
		printf( "FAIL %s:%d: %s = %i, wanted %i\n", __FILE__, __LINE__, #actual, check_actual, check_wanted ); \
	} \
} while ( 0 )

#define CHECK_STR( actual, wanted ) do { \
	const char *check_actual = ( actual ); \
	const char *check_wanted = ( wanted ); \
	tests_run++; \
	if ( strcmp( check_actual, check_wanted ) != 0 ) { \
		tests_failed++; \
		printf( "FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, check_actual, check_wanted ); \
	} \
} while ( 0 )

// the queue is 300 KB, one instance for the whole test
static rs_record_queue_t queue;

static void Push( int number ) {
	rs_record_t	rec;
	char		id[RS_DATA_RECORD_ID_LEN];

	memset( &rec, 0, sizeof( rec ) );
	rec.mstime = number;
	snprintf( id, sizeof( id ), "id%i", number );
	RS_RecordQueuePush( &queue, &rec, id, 0 );
}

static void Reset( void ) {
	RS_RecordQueueInit( &queue );
}


static void TestId( void ) {
	byte		bytes[16];
	char		id[RS_DATA_RECORD_ID_LEN];
	int			i;

	for ( i = 0; i < 16; i++ ) {
		bytes[i] = (byte)( i * 17 );	// 00 11 22 .. ff
	}
	RS_RecordIdFromBytes( bytes, id );
	CHECK_STR( id, "00112233445566778899aabbccddeeff" );
	CHECK_INT( (int)strlen( id ), 32 );
	CHECK_INT( RS_DATA_RECORD_ID_LEN, 33 );
}


static void TestBackoffDelay( void ) {
	// 5 s, doubling, capped at 5 minutes
	CHECK_INT( RS_RecordRetryDelayMs( 0 ), 5000 );
	CHECK_INT( RS_RecordRetryDelayMs( 1 ), 5000 );
	CHECK_INT( RS_RecordRetryDelayMs( 2 ), 10000 );
	CHECK_INT( RS_RecordRetryDelayMs( 3 ), 20000 );
	CHECK_INT( RS_RecordRetryDelayMs( 4 ), 40000 );
	CHECK_INT( RS_RecordRetryDelayMs( 6 ), 160000 );
	CHECK_INT( RS_RecordRetryDelayMs( 7 ), 300000 );		// capped
	CHECK_INT( RS_RecordRetryDelayMs( 40 ), 300000 );
	CHECK_INT( RS_RecordRetryDelayMs( 100000 ), 300000 );

	// jitter takes at most a quarter off and never adds: never above the cap
	CHECK_INT( RS_RecordRetryDelayJitterMs( 1, 0 ), 5000 );
	CHECK_INT( RS_RecordRetryDelayJitterMs( 1, 1250 ), 3750 );		// the most jitter
	{
		unsigned int rnd;
		int			 attempts;

		for ( attempts = 1; attempts <= 12; attempts++ ) {
			int nominal = RS_RecordRetryDelayMs( attempts );

			for ( rnd = 0; rnd < 100000; rnd += 997 ) {
				int jittered = RS_RecordRetryDelayJitterMs( attempts, rnd );

				CHECK( jittered <= nominal && jittered >= nominal - nominal / 4 );
			}
		}
	}
}


static void TestOrderAndDelivery( void ) {
	const rs_record_entry_t	*e;
	rs_record_queue_stats_t	st;

	Reset();
	CHECK( RS_RecordQueueNext( &queue, 0 ) == NULL );		// empty

	Push( 1 );
	Push( 2 );
	Push( 3 );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, 3 );

	e = RS_RecordQueueNext( &queue, 0 );
	CHECK( e != NULL && !strcmp( e->id, "id1" ) );
	CHECK_INT( e->rec.mstime, 1 );
	// one record at a time: the second must wait for the first
	CHECK( RS_RecordQueueNext( &queue, 0 ) == NULL );
	CHECK( RS_RecordQueueNext( &queue, 100000 ) == NULL );

	CHECK( RS_RecordQueueResult( &queue, "id1", RS_ERR_NONE, 10 ) );
	e = RS_RecordQueueNext( &queue, 10 );
	CHECK( e != NULL && !strcmp( e->id, "id2" ) );
	CHECK( RS_RecordQueueResult( &queue, "id2", RS_ERR_NONE, 11 ) );
	e = RS_RecordQueueNext( &queue, 11 );
	CHECK( e != NULL && !strcmp( e->id, "id3" ) );
	CHECK( RS_RecordQueueResult( &queue, "id3", RS_ERR_NONE, 12 ) );
	CHECK( RS_RecordQueueNext( &queue, 12 ) == NULL );

	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, 0 );
	CHECK_INT( st.delivered, 3 );
	CHECK_INT( st.dropped, 0 );
	CHECK_INT( st.rejected, 0 );
	CHECK_INT( st.retries, 0 );
}


static void TestRetryUnavailable( void ) {
	const rs_record_entry_t	*e;
	rs_record_queue_stats_t	st;
	int						now = 5000;
	int						expectDelay[] = { 5000, 10000, 20000, 40000, 80000, 160000, 300000, 300000 };
	int						i;

	Reset();
	Push( 1 );
	Push( 2 );

	for ( i = 0; i < 8; i++ ) {
		e = RS_RecordQueueNext( &queue, now );
		CHECK( e != NULL && !strcmp( e->id, "id1" ) );
		CHECK( RS_RecordQueueResult( &queue, "id1", RS_ERR_UNAVAILABLE, now ) );

		// strict ordering: id2 never overtakes the failing id1
		CHECK( RS_RecordQueueNext( &queue, now ) == NULL );
		CHECK( RS_RecordQueueNext( &queue, now + expectDelay[i] - 1 ) == NULL );
		now += expectDelay[i];
	}

	// the outage is over
	e = RS_RecordQueueNext( &queue, now );
	CHECK( e != NULL && !strcmp( e->id, "id1" ) );
	CHECK_INT( e->attempts, 8 );
	CHECK( RS_RecordQueueResult( &queue, "id1", RS_ERR_NONE, now ) );
	e = RS_RecordQueueNext( &queue, now );
	CHECK( e != NULL && !strcmp( e->id, "id2" ) );
	CHECK( RS_RecordQueueResult( &queue, "id2", RS_ERR_NONE, now ) );

	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.delivered, 2 );
	CHECK_INT( st.retries, 8 );
	CHECK_INT( st.queued, 0 );
	CHECK_INT( st.rejected, 0 );
}


static void TestNoRetryOnFinalErrors( void ) {
	static const rs_errcode_t finals[] = {
		RS_ERR_BAD_REQUEST, RS_ERR_DENIED, RS_ERR_NOT_FOUND, RS_ERR_INTERNAL, RS_ERR_UNCONFIGURED, RS_ERR_RATE_LIMITED
	};
	const rs_record_entry_t	*e;
	rs_record_queue_stats_t	st;
	size_t					i;

	for ( i = 0; i < sizeof( finals ) / sizeof( finals[0] ); i++ ) {
		Reset();
		Push( 1 );
		Push( 2 );

		e = RS_RecordQueueNext( &queue, 0 );
		CHECK( e != NULL && !strcmp( e->id, "id1" ) );
		CHECK( RS_RecordQueueResult( &queue, "id1", finals[i], 0 ) );

		// the bad record is gone for good and does not block the next one
		e = RS_RecordQueueNext( &queue, 0 );
		CHECK( e != NULL && !strcmp( e->id, "id2" ) );
		CHECK_INT( e->attempts, 0 );

		RS_RecordQueueGetStats( &queue, &st );
		CHECK_INT( st.rejected, 1 );
		CHECK_INT( st.retries, 0 );
		CHECK_INT( st.delivered, 0 );
		CHECK_INT( st.queued, 1 );
	}
}


static void TestDedupe( void ) {
	rs_record_t				rec;
	rs_record_queue_stats_t	st;
	const rs_record_entry_t	*e;

	Reset();
	memset( &rec, 0, sizeof( rec ) );
	rec.mstime = 111;
	CHECK_INT( RS_RecordQueuePush( &queue, &rec, "same", 0 ), RS_RECORD_PUSH_QUEUED );
	rec.mstime = 222;
	CHECK_INT( RS_RecordQueuePush( &queue, &rec, "same", 0 ), RS_RECORD_PUSH_DUPLICATE );
	CHECK_INT( RS_RecordQueuePush( &queue, &rec, "other", 0 ), RS_RECORD_PUSH_QUEUED );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, 2 );

	// the first copy is the one that stays
	e = RS_RecordQueueNext( &queue, 0 );
	CHECK( e != NULL && e->rec.mstime == 111 );

	// a duplicate of the record that is in flight is refused too
	CHECK_INT( RS_RecordQueuePush( &queue, &rec, "same", 0 ), RS_RECORD_PUSH_DUPLICATE );
	CHECK( RS_RecordQueueResult( &queue, "same", RS_ERR_NONE, 0 ) );
	// once delivered the id is free again (the backend dedupes beyond the queue)
	CHECK_INT( RS_RecordQueuePush( &queue, &rec, "same", 0 ), RS_RECORD_PUSH_QUEUED );
}


static void TestUnknownResult( void ) {
	rs_record_queue_stats_t st;

	Reset();
	Push( 1 );
	CHECK( !RS_RecordQueueResult( &queue, "nope", RS_ERR_NONE, 0 ) );
	CHECK( !RS_RecordQueueResult( &queue, "nope", RS_ERR_UNAVAILABLE, 0 ) );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, 1 );
	CHECK_INT( st.delivered, 0 );
	CHECK_INT( st.retries, 0 );
}


static void TestOverflowDropsOldest( void ) {
	const rs_record_entry_t	*e;
	rs_record_queue_stats_t	st;
	char					id[RS_DATA_RECORD_ID_LEN];
	rs_record_t				rec;
	int						i;

	Reset();
	for ( i = 1; i <= RS_RECORD_QUEUE_MAX; i++ ) {
		Push( i );
	}
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, RS_RECORD_QUEUE_MAX );
	CHECK_INT( st.dropped, 0 );

	// one more: the oldest waiting record (1) is dropped, the newest is kept
	memset( &rec, 0, sizeof( rec ) );
	rec.mstime = RS_RECORD_QUEUE_MAX + 1;
	snprintf( id, sizeof( id ), "id%i", RS_RECORD_QUEUE_MAX + 1 );
	CHECK_INT( RS_RecordQueuePush( &queue, &rec, id, 0 ), RS_RECORD_PUSH_DROPPED_OLDEST );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, RS_RECORD_QUEUE_MAX );
	CHECK_INT( st.dropped, 1 );

	e = RS_RecordQueueNext( &queue, 0 );
	CHECK( e != NULL && !strcmp( e->id, "id2" ) );

	// the head is in flight now: the next overflow drops the one behind it
	Push( 1000 );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.dropped, 2 );
	CHECK_INT( st.queued, RS_RECORD_QUEUE_MAX );

	// the in-flight record still finds its entry and the order of the rest is kept
	CHECK( RS_RecordQueueResult( &queue, "id2", RS_ERR_NONE, 0 ) );
	for ( i = 4; i <= RS_RECORD_QUEUE_MAX + 1; i++ ) {
		snprintf( id, sizeof( id ), "id%i", i );
		e = RS_RecordQueueNext( &queue, 0 );
		CHECK( e != NULL && !strcmp( e->id, id ) );
		CHECK( RS_RecordQueueResult( &queue, id, RS_ERR_NONE, 0 ) );
	}
	e = RS_RecordQueueNext( &queue, 0 );
	CHECK( e != NULL && !strcmp( e->id, "id1000" ) );
	CHECK( RS_RecordQueueResult( &queue, "id1000", RS_ERR_NONE, 0 ) );
	CHECK( RS_RecordQueueNext( &queue, 0 ) == NULL );

	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.delivered, RS_RECORD_QUEUE_MAX );	// 258 pushed, 2 dropped
}


static void TestRingWrap( void ) {
	const rs_record_entry_t	*e;
	char					id[RS_DATA_RECORD_ID_LEN];
	int						i;

	// push and drain more than the capacity, so the head index wraps
	Reset();
	for ( i = 1; i <= 3 * RS_RECORD_QUEUE_MAX; i++ ) {
		Push( i );
		snprintf( id, sizeof( id ), "id%i", i );
		e = RS_RecordQueueNext( &queue, 0 );
		CHECK( e != NULL && !strcmp( e->id, id ) );
		CHECK( RS_RecordQueueResult( &queue, id, RS_ERR_NONE, 0 ) );
	}
	CHECK_INT( queue.stats.delivered, 3 * RS_RECORD_QUEUE_MAX );
	CHECK_INT( queue.count, 0 );
}


static void TestDeferred( void ) {
	const rs_record_entry_t	*e;
	rs_record_queue_stats_t	st;

	Reset();
	Push( 1 );
	e = RS_RecordQueueNext( &queue, 100 );
	CHECK( e != NULL );
	// the job could not be started: back to waiting, with the first backoff
	RS_RecordQueueDeferred( &queue, "id1", 100 );
	CHECK( RS_RecordQueueNext( &queue, 5099 ) == NULL );
	e = RS_RecordQueueNext( &queue, 5100 );
	CHECK( e != NULL && !strcmp( e->id, "id1" ) );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.retries, 0 );		// nothing was submitted, so nothing failed
	CHECK_INT( st.queued, 1 );
}


static void TestClockWrap( void ) {
	const rs_record_entry_t	*e;
	int						near = 2147483000;

	// Sys_Milliseconds wraps after 24 days: the due test compares differences
	Reset();
	Push( 1 );
	e = RS_RecordQueueNext( &queue, near );
	CHECK( e != NULL );
	CHECK( RS_RecordQueueResult( &queue, "id1", RS_ERR_UNAVAILABLE, near ) );
	CHECK( RS_RecordQueueNext( &queue, near + 500 ) == NULL );
	e = RS_RecordQueueNext( &queue, (int)( (unsigned)near + 5000u ) );	// wrapped to negative
	CHECK( e != NULL );
}


// a connection error is retried for ever, an answer of the API server (limited)
// is given up after RS_RECORD_RETRY_LIMIT attempts
static void TestRetryLimit( void ) {
	const rs_record_entry_t	*e;
	rs_record_queue_stats_t	st;
	int						now = 0;
	int						i;

	Reset();
	Push( 1 );
	Push( 2 );

	// 100 connection errors: still queued, still the head
	for ( i = 0; i < 100; i++ ) {
		e = RS_RecordQueueNext( &queue, now );
		CHECK( e != NULL && !strcmp( e->id, "id1" ) );
		CHECK( RS_RecordQueueResultEx( &queue, "id1", RS_ERR_UNAVAILABLE, qfalse, now, 0 ) );
		now += RS_RECORD_RETRY_MAX_MS;
	}
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, 2 );
	CHECK_INT( st.rejected, 0 );
	CHECK_INT( st.retries, 100 );

	// 429/5xx answers: the tenth gives the record up, the one behind it is next
	Reset();
	Push( 1 );
	Push( 2 );
	for ( i = 0; i < RS_RECORD_RETRY_LIMIT - 1; i++ ) {
		e = RS_RecordQueueNext( &queue, now );
		CHECK( e != NULL && !strcmp( e->id, "id1" ) );
		CHECK( RS_RecordQueueResultEx( &queue, "id1", RS_ERR_UNAVAILABLE, qtrue, now, 0 ) );
		now += RS_RECORD_RETRY_MAX_MS;
	}
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, 2 );
	CHECK_INT( st.rejected, 0 );
	e = RS_RecordQueueNext( &queue, now );
	CHECK( e != NULL && !strcmp( e->id, "id1" ) );
	CHECK_INT( e->limitedFailures, RS_RECORD_RETRY_LIMIT - 1 );
	CHECK( RS_RecordQueueResultEx( &queue, "id1", RS_ERR_UNAVAILABLE, qtrue, now, 0 ) );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.queued, 1 );
	CHECK_INT( st.rejected, 1 );
	CHECK_INT( st.delivered, 0 );
	e = RS_RecordQueueNext( &queue, now );
	CHECK( e != NULL && !strcmp( e->id, "id2" ) );

	// mixed: connection errors do not count against the limit
	Reset();
	Push( 1 );
	for ( i = 0; i < RS_RECORD_RETRY_LIMIT * 3; i++ ) {
		e = RS_RecordQueueNext( &queue, now );
		CHECK( e != NULL );
		CHECK( RS_RecordQueueResultEx( &queue, "id1", RS_ERR_UNAVAILABLE, ( i % 2 ) ? qtrue : qfalse, now, 0 ) );
		now += RS_RECORD_RETRY_MAX_MS;
		RS_RecordQueueGetStats( &queue, &st );
		if ( st.queued == 0 ) {
			break;
		}
	}
	CHECK_INT( i, RS_RECORD_RETRY_LIMIT * 2 - 1 );		// the 10th limited failure is the 20th result
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.rejected, 1 );

	// success after limited failures delivers, the counter dies with the entry
	Reset();
	Push( 1 );
	e = RS_RecordQueueNext( &queue, now );
	CHECK( RS_RecordQueueResultEx( &queue, "id1", RS_ERR_UNAVAILABLE, qtrue, now, 0 ) );
	now += RS_RECORD_RETRY_MAX_MS;
	e = RS_RecordQueueNext( &queue, now );
	CHECK( e != NULL );
	CHECK( RS_RecordQueueResultEx( &queue, "id1", RS_ERR_NONE, qfalse, now, 0 ) );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.delivered, 1 );

	// final errors are final even when marked limited
	Reset();
	Push( 1 );
	e = RS_RecordQueueNext( &queue, now );
	CHECK( RS_RecordQueueResultEx( &queue, "id1", RS_ERR_BAD_REQUEST, qtrue, now, 0 ) );
	RS_RecordQueueGetStats( &queue, &st );
	CHECK_INT( st.rejected, 1 );
	CHECK_INT( st.queued, 0 );
}


// the backoff has jitter that never reaches the next attempt earlier than 3/4 of the delay
static void TestJitterAndAge( void ) {
	const rs_record_entry_t	*e;
	rs_record_t				rec;

	Reset();
	memset( &rec, 0, sizeof( rec ) );
	RS_RecordQueuePush( &queue, &rec, "id1", 1000 );
	e = RS_RecordQueueNext( &queue, 1000 );
	CHECK( e != NULL );
	CHECK_INT( RS_RecordQueueAgeSeconds( e, 1000 ), 0 );
	CHECK_INT( RS_RecordQueueAgeSeconds( e, 1999 ), 0 );
	CHECK_INT( RS_RecordQueueAgeSeconds( e, 61000 ), 60 );
	CHECK_INT( RS_RecordQueueAgeSeconds( e, 500 ), 0 );		// the clock went backwards: no negative age
	// wrapped clock
	Reset();
	RS_RecordQueuePush( &queue, &rec, "id2", 2147483000 );
	e = RS_RecordQueueNext( &queue, 2147483000 );
	CHECK_INT( RS_RecordQueueAgeSeconds( e, (int)( (unsigned)2147483000 + 5000u ) ), 5 );

	// rnd of the most jitter: due at 3/4 of 5 s
	Reset();
	RS_RecordQueuePush( &queue, &rec, "id3", 0 );
	e = RS_RecordQueueNext( &queue, 0 );
	CHECK( RS_RecordQueueResultEx( &queue, "id3", RS_ERR_UNAVAILABLE, qfalse, 0, 1250 ) );
	CHECK( RS_RecordQueueNext( &queue, 3749 ) == NULL );
	CHECK( RS_RecordQueueNext( &queue, 3750 ) != NULL );
}


int main( void ) {
	TestId();
	TestBackoffDelay();
	TestOrderAndDelivery();
	TestRetryUnavailable();
	TestNoRetryOnFinalErrors();
	TestDedupe();
	TestUnknownResult();
	TestOverflowDropsOldest();
	TestRingWrap();
	TestDeferred();
	TestClockWrap();
	TestRetryLimit();
	TestJitterAndAge();

	printf( "record queue: %i checks, %i failed\n", tests_run, tests_failed );
	return tests_failed != 0 ? 1 : 0;
}
