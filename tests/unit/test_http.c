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
// test_http.c -- unit test of the HTTP session (rs_http.c) and the text
// conversion (rs_utf8.c): the register-server request against the spec's test
// vector, the key file, the error table, the register state machine, the token
// handling of RS_HttpCall (401, 403, 24 hour age, outage) and the breaker.  The
// transport is a function pointer: no curl, no network, no server.
// It is built by tests/unit/run_unit.sh.

#include "../../code/recordsystem/rs_local.h"
#include "../../code/recordsystem/rs_http.h"
#include "../../code/recordsystem/rs_utf8.h"

#include "stubs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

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
		printf( "FAIL %s:%d: %s is %d, wanted %d\n", __FILE__, __LINE__, #actual, check_actual, check_wanted ); \
	} \
} while ( 0 )

#define CHECK_STR( actual, wanted ) do { \
	const char *check_actual = ( actual ); \
	const char *check_wanted = ( wanted ); \
	tests_run++; \
	if ( strcmp( check_actual, check_wanted ) != 0 ) { \
		tests_failed++; \
		printf( "FAIL %s:%d: %s\n  got    '%s'\n  wanted '%s'\n", __FILE__, __LINE__, #actual, check_actual, check_wanted ); \
	} \
} while ( 0 )


/* ---- the scripted transport and the clock ---------------------------------------- */

#define MOCK_MAX	32

typedef struct mock_answer_s {
	int			status;		// 0 = no answer (connection failure)
	const char	*body;
	int			retryAfter;
	long long	dateEpoch;
	qboolean	tooLarge;
	const char	*error;
} mock_answer_t;

typedef struct mock_seen_s {
	char	method[8];
	char	url[300];
	char	bearer[64];
	char	timestamp[32];
	char	body[4096];
	qboolean	hasSignature;
} mock_seen_t;

static mock_answer_t	mock_answers[MOCK_MAX];
static int				mock_answer_count;
static int				mock_next;
static mock_seen_t		mock_seen[MOCK_MAX];
static int				mock_seen_count;
static long long		mock_now;
static int				mock_random_counter;

static void MockReset( void ) {
	mock_answer_count = 0;
	mock_next = 0;
	mock_seen_count = 0;
}

static void MockAdd( int status, const char *body ) {
	mock_answer_t *a = &mock_answers[mock_answer_count++];

	memset( a, 0, sizeof( *a ) );
	a->status = status;
	a->body = body;
}

static void MockAddFull( int status, const char *body, int retryAfter, long long dateEpoch ) {
	mock_answer_t *a = &mock_answers[mock_answer_count++];

	memset( a, 0, sizeof( *a ) );
	a->status = status;
	a->body = body;
	a->retryAfter = retryAfter;
	a->dateEpoch = dateEpoch;
}

static void MockAddFail( const char *error ) {
	mock_answer_t *a = &mock_answers[mock_answer_count++];

	memset( a, 0, sizeof( *a ) );
	a->error = error;
}

static qboolean MockTransport( const rs_http_request_t *req, rs_http_response_t *resp ) {
	mock_seen_t		*seen = &mock_seen[mock_seen_count++];
	mock_answer_t	*a;

	memset( seen, 0, sizeof( *seen ) );
	Q_strncpyz( seen->method, req->method, sizeof( seen->method ) );
	Q_strncpyz( seen->url, req->url, sizeof( seen->url ) );
	if ( req->bearer != NULL ) {
		Q_strncpyz( seen->bearer, req->bearer, sizeof( seen->bearer ) );
	}
	if ( req->timestamp != NULL ) {
		Q_strncpyz( seen->timestamp, req->timestamp, sizeof( seen->timestamp ) );
	}
	if ( req->body != NULL ) {
		Q_strncpyz( seen->body, req->body, sizeof( seen->body ) );
	}
	seen->hasSignature = ( req->signature != NULL && strlen( req->signature ) == 128 ) ? qtrue : qfalse;

	if ( mock_next >= mock_answer_count ) {
		Q_strncpyz( resp->error, "script ended", sizeof( resp->error ) );
		return qfalse;
	}
	a = &mock_answers[mock_next++];
	if ( a->status == 0 ) {
		Q_strncpyz( resp->error, a->error != NULL ? a->error : "connect failed", sizeof( resp->error ) );
		return qfalse;
	}
	resp->status = a->status;
	if ( a->body != NULL ) {
		resp->body = strdup( a->body );
		resp->bodyLen = (int)strlen( a->body );
	}
	resp->retryAfter = a->retryAfter;
	resp->dateEpoch = a->dateEpoch;
	resp->tooLarge = a->tooLarge;
	return qtrue;
}

static long long MockClock( void ) {
	return mock_now;
}

// deterministic "random" bytes: a counter, so nonces differ and tests repeat
static qboolean MockRandom( unsigned char *buf, int len ) {
	int i;

	mock_random_counter++;
	for ( i = 0; i < len; i++ ) {
		buf[i] = (unsigned char)( mock_random_counter * 31 + i );
	}
	return qtrue;
}


/* ---- fixtures ------------------------------------------------------------------------ */

static const char TOKEN1[] = "q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
static const char TOKEN2[] = "q3i1_BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB";

static const char APPROVED1[] =
	"{\"status\":\"approved\",\"server_id\":7,\"server_uuid\":\"56475aa7-5463-474c-0285-df5dbf2bcab7\","
	"\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\","
	"\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60,\"server_time\":1795900000}";
static const char APPROVED2[] =
	"{\"status\":\"approved\",\"server_id\":7,\"server_uuid\":\"56475aa7-5463-474c-0285-df5dbf2bcab7\","
	"\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\","
	"\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60,\"server_time\":1795900000}";

// a window of ten minutes, for the tests that move the clock a lot
static const char APPROVED_LONG[] =
	"{\"status\":\"approved\",\"server_id\":7,\"server_uuid\":\"56475aa7-5463-474c-0285-df5dbf2bcab7\","
	"\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\","
	"\"token_expires_in\":600,\"heartbeat_min\":30,\"heartbeat_max\":60,\"server_time\":1795900000}";

static char			test_dir[256];
static char			key_path[300];

static void FillSeed( unsigned char seed[32] ) {
	int i;

	for ( i = 0; i < 32; i++ ) {
		seed[i] = (unsigned char)i;
	}
}

static void FillSnapshot( rs_http_snapshot_t *snap ) {
	memset( snap, 0, sizeof( *snap ) );
	Q_strncpyz( snap->name, "^1Test", sizeof( snap->name ) );
	snap->port = 27960;
	Q_strncpyz( snap->map, "st1", sizeof( snap->map ) );
	snap->physic = 1;
	snap->mode = 0;
	Q_strncpyz( snap->gameVersion, "1.0", sizeof( snap->gameVersion ) );
	Q_strncpyz( snap->odfeVersion, "test", sizeof( snap->odfeVersion ) );
}

// a session on the key file of the test directory (removed first, so a new key)
static qboolean StartSession( const char *url ) {
	rs_http_config_t	cfg;
	rs_http_snapshot_t	snap;

	RS_HttpShutdown();
	unlink( key_path );
	memset( &cfg, 0, sizeof( cfg ) );
	Q_strncpyz( cfg.url, url, sizeof( cfg.url ) );
	Q_strncpyz( cfg.keyFile, key_path, sizeof( cfg.keyFile ) );
	mock_now = 1795900000;
	RS_HttpSetClock( MockClock );
	RS_HttpSetRandom( MockRandom );
	MockReset();
	if ( !RS_HttpInit( &cfg, MockTransport ) ) {
		return qfalse;
	}
	FillSnapshot( &snap );
	RS_HttpSetSnapshot( &snap );
	return qtrue;
}


/* ---- tests ---------------------------------------------------------------------------- */

static void TestUtf8( void ) {
	char out[64];

	// Latin1 -> UTF-8
	CHECK_INT( RS_Latin1ToUtf8( "abc", -1, out, sizeof( out ) ), 3 );
	CHECK_STR( out, "abc" );
	CHECK_INT( RS_Latin1ToUtf8( "caf\xe9", -1, out, sizeof( out ) ), 5 );
	CHECK_STR( out, "caf\xc3\xa9" );
	// controls are dropped, the colour caret stays
	RS_Latin1ToUtf8( "^1a\nb\tc\x01", -1, out, sizeof( out ) );
	CHECK_STR( out, "^1abc" );
	// character limit and byte limit (never cuts a sequence)
	RS_Latin1ToUtf8( "abcdef", 3, out, sizeof( out ) );
	CHECK_STR( out, "abc" );
	CHECK_INT( RS_Latin1ToUtf8( "\xe9\xe9\xe9", -1, out, 6 ), 4 );
	CHECK_STR( out, "\xc3\xa9\xc3\xa9" );
	CHECK_INT( RS_Latin1ToUtf8( "abc", -1, out, 1 ), 0 );

	// UTF-8 -> Latin1
	RS_Utf8ToLatin1( "caf\xc3\xa9", out, sizeof( out ) );
	CHECK_STR( out, "caf\xe9" );
	RS_Utf8ToLatin1( "\xe2\x82\xac", out, sizeof( out ) );			// the euro sign is not Latin1
	CHECK_STR( out, "?" );
	RS_Utf8ToLatin1( "\xf0\x9f\x98\x80x", out, sizeof( out ) );		// an emoji
	CHECK_STR( out, "?x" );
	RS_Utf8ToLatin1( "a\xc3", out, sizeof( out ) );					// truncated sequence
	CHECK_STR( out, "a?" );
	RS_Utf8ToLatin1( "a\xc0\xafz", out, sizeof( out ) );			// overlong
	CHECK_STR( out, "a??z" );
	RS_Utf8ToLatin1( "\xed\xa0\x80", out, sizeof( out ) );			// a surrogate
	CHECK( strchr( out, '\xed' ) == NULL && out[0] == '?' );
	RS_Utf8ToLatin1( "\x80\xbf", out, sizeof( out ) );				// stray continuation bytes
	CHECK_STR( out, "??" );
	RS_Utf8ToLatin1( "\xf4\x90\x80\x80", out, sizeof( out ) );		// beyond U+10FFFF
	CHECK( out[0] == '?' );
	RS_Utf8ToLatin1( "a\nb\x01" "c", out, sizeof( out ) );
	CHECK_STR( out, "abc" );
	CHECK_INT( RS_Utf8ToLatin1( "abcdef", out, 4 ), 3 );
	CHECK_STR( out, "abc" );
	CHECK_INT( RS_Utf8Prefix( "a\xc3\xa9" "b", 2 ), 1 );
	CHECK_INT( RS_Utf8Prefix( "a\xc3\xa9" "b", 3 ), 3 );
}


static void TestVector( void ) {
	// the vector of the spec (README 3.2): the body, its hash and the signature
	static const char specBody[] =
		"{\"nonce\":\"00112233445566778899aabbccddeeff\",\"public_key\":\"A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg\","
		"\"trigger\":\"start\",\"name\":\"^1Test\",\"port\":27960,\"map\":\"st1\",\"physic\":1,\"mode\":-1,"
		"\"game_version\":\"1.0\",\"odfe_version\":\"test\",\"players\":[]}";
	unsigned char		seed[32];
	rs_http_identity_t	id;
	rs_http_snapshot_t	snap;
	char				*body;
	char				signature[129];

	FillSeed( seed );
	RS_HttpIdentityFromSeed( seed, &id );
	CHECK_STR( id.publicKey, "A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg" );
	CHECK_STR( id.keyId, "56475aa75463474c0285df5dbf2bcab73da651358839e9b77481b2eab107708c" );
	CHECK_STR( id.uuid, "56475aa7-5463-474c-0285-df5dbf2bcab7" );
	CHECK_STR( id.fingerprint, "56475aa7" );

	FillSnapshot( &snap );
	body = RS_HttpBuildRegisterBody( &id, &snap, RS_HTTP_TRIGGER_START, "00112233445566778899aabbccddeeff" );
	CHECK( body != NULL );
	if ( body != NULL ) {
		CHECK_STR( body, specBody );
		RS_HttpRegisterSign( &id, "/api/ingame/register-server", "1795900000", body, (int)strlen( body ), signature );
		CHECK_STR( signature, "9d3b9f470701865479a68d6d3fc2a189851c108779a924b55019042d549295b13cb21cab09f5ca320b47dd467da9061d9efeb084a7fcd004a8e8d8e6e293dd01" );
		free( body );
	}

	// optional fields, Latin1 name, a player
	snap.maxPlayers = 16;
	snap.speedAwardMs = 1234;
	Q_strncpyz( snap.speedAwardName, "Sp\xe9" "ed", sizeof( snap.speedAwardName ) );
	Q_strncpyz( snap.name, "caf\xe9 \"q\"", sizeof( snap.name ) );
	snap.playerCount = 1;
	snap.player[0].slot = 3;
	Q_strncpyz( snap.player[0].name, "^2Pl\xe4yer", sizeof( snap.player[0].name ) );
	snap.player[0].uid = 42;
	Q_strncpyz( snap.player[0].ip, "10.1.2.3", sizeof( snap.player[0].ip ) );
	snap.player[0].ping = 5000;
	body = RS_HttpBuildRegisterBody( &id, &snap, RS_HTTP_TRIGGER_MAP_CHANGE, "00112233445566778899aabbccddeeff" );
	CHECK( body != NULL );
	if ( body != NULL ) {
		CHECK( strstr( body, "\"trigger\":\"map_change\"" ) != NULL );
		CHECK( strstr( body, "\"name\":\"caf\xc3\xa9 \\\"q\\\"\"" ) != NULL );
		CHECK( strstr( body, "\"max_players\":16" ) != NULL );
		CHECK( strstr( body, "\"speedaward_ms\":1234,\"speedaward_name\":\"Sp\xc3\xa9" "ed\"" ) != NULL );
		CHECK( strstr( body, "\"players\":[{\"slot\":3,\"name\":\"^2Pl\xc3\xa4yer\",\"uid\":42,\"ip\":\"10.1.2.3\",\"ping\":999,\"mstime\":0}]" ) != NULL );
		free( body );
	}

	// 64 players with 255 character names do not fit 32 KiB: players are left out, the body stays valid
	memset( &snap, 0, sizeof( snap ) );
	FillSnapshot( &snap );
	snap.playerCount = 64;
	{
		int i;

		for ( i = 0; i < 64; i++ ) {
			memset( snap.player[i].name, '\xe9', 254 );
			snap.player[i].name[254] = '\0';
			memset( snap.player[i].spectating, '\xe9', 254 );
			snap.player[i].spectating[254] = '\0';
		}
	}
	body = RS_HttpBuildRegisterBody( &id, &snap, RS_HTTP_TRIGGER_HEARTBEAT, "00112233445566778899aabbccddeeff" );
	CHECK( body != NULL );
	if ( body != NULL ) {
		CHECK( (int)strlen( body ) <= RS_HTTP_MAX_REGISTER_BODY );
		free( body );
	}
}


static void TestDate( void ) {
	long long epoch = 0;

	CHECK( RS_HttpParseDate( "Sun, 06 Nov 1994 08:49:37 GMT", &epoch ) );
	CHECK( epoch == 784111777LL );
	CHECK( RS_HttpParseDate( "Thu, 01 Jan 1970 00:00:00 GMT", &epoch ) && epoch == 0 );
	CHECK( RS_HttpParseDate( "Fri, 29 Feb 2008 12:00:00 GMT", &epoch ) && epoch == 1204286400LL );
	CHECK( !RS_HttpParseDate( "garbage", &epoch ) );
	CHECK( !RS_HttpParseDate( "Sun, 06 Foo 1994 08:49:37 GMT", &epoch ) );
	CHECK( !RS_HttpParseDate( "Sun, 36 Nov 1994 08:49:37 GMT", &epoch ) );
	CHECK( !RS_HttpParseDate( "", &epoch ) );
}


static void TestKeyFile( void ) {
	unsigned char	a[32], b[32];
	qboolean		created, loose;
	char			err[160];
	char			path[320];
	struct stat		st;
	FILE			*f;

	Com_sprintf( path, sizeof( path ), "%s/key_test", test_dir );
	unlink( path );
	RS_HttpSetRandom( MockRandom );

	CHECK( RS_HttpKeyLoadOrCreate( path, a, &created, &loose, err, sizeof( err ) ) );
	CHECK( created );
	CHECK( stat( path, &st ) == 0 );
	CHECK_INT( (int)( st.st_mode & 0777 ), 0600 );
	CHECK_INT( (int)st.st_size, 32 );

	// the second start reads the same seed and does not create anything
	CHECK( RS_HttpKeyLoadOrCreate( path, b, &created, &loose, err, sizeof( err ) ) );
	CHECK( !created && !loose );
	CHECK( memcmp( a, b, 32 ) == 0 );

	// group readable: a warning flag, still loaded
	chmod( path, 0640 );
	CHECK( RS_HttpKeyLoadOrCreate( path, b, &created, &loose, err, sizeof( err ) ) );
	CHECK( loose );
	chmod( path, 0600 );

	// a file of the wrong size is an error and is never replaced
	f = fopen( path, "wb" );
	fwrite( "short", 1, 5, f );
	fclose( f );
	CHECK( !RS_HttpKeyLoadOrCreate( path, b, &created, &loose, err, sizeof( err ) ) );
	CHECK( err[0] != '\0' );
	CHECK( stat( path, &st ) == 0 && st.st_size == 5 );
	f = fopen( path, "wb" );
	{
		unsigned char big[33] = { 0 };

		fwrite( big, 1, sizeof( big ), f );
	}
	fclose( f );
	CHECK( !RS_HttpKeyLoadOrCreate( path, b, &created, &loose, err, sizeof( err ) ) );
	unlink( path );

	// no directory: an error, no file left behind
	Com_sprintf( path, sizeof( path ), "%s/nodir/key", test_dir );
	CHECK( !RS_HttpKeyLoadOrCreate( path, b, &created, &loose, err, sizeof( err ) ) );
}


static void TestErrorMapping( void ) {
	rs_err_t err;

#define ERRBODY( code ) "{\"error\":{\"code\":\"" code "\",\"text\":\"t\"}}"
	RS_HttpMapError( 400, ERRBODY( "bad_request" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	RS_HttpMapError( 413, ERRBODY( "payload_too_large" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	RS_HttpMapError( 415, ERRBODY( "unsupported_media_type" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	RS_HttpMapError( 405, ERRBODY( "method_not_allowed" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	RS_HttpMapError( 404, ERRBODY( "not_found" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_NOT_FOUND );
	RS_HttpMapError( 401, ERRBODY( "token_expired" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpMapError( 401, ERRBODY( "bad_signature" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpMapError( 401, ERRBODY( "replayed" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpMapError( 403, ERRBODY( "not_approved" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_DENIED );
	RS_HttpMapError( 403, ERRBODY( "rejected" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_DENIED );
	RS_HttpMapError( 403, ERRBODY( "disabled" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_DENIED );
	RS_HttpMapError( 403, ERRBODY( "reapproval_pending" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_DENIED );
	RS_HttpMapError( 403, ERRBODY( "denied" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_DENIED );
	RS_HttpMapError( 429, ERRBODY( "rate_limited" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_RATE_LIMITED );
	CHECK( !err.limited );
	RS_HttpMapError( 409, ERRBODY( "id_conflict" ), qtrue, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	RS_HttpMapError( 501, ERRBODY( "unconfigured" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNCONFIGURED );
	RS_HttpMapError( 500, ERRBODY( "internal" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
	RS_HttpMapError( 503, ERRBODY( "unavailable" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	RS_HttpMapError( 503, ERRBODY( "queue_full" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );

	// records/submit: a 429 and a 500 are retried by the queue, counted against the limit
	RS_HttpMapError( 429, ERRBODY( "rate_limited" ), qtrue, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	RS_HttpMapError( 500, ERRBODY( "internal" ), qtrue, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	RS_HttpMapError( 400, ERRBODY( "bad_request" ), qtrue, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );

	// no usable body (a proxy page): the status decides
	RS_HttpMapError( 502, "<html>Bad gateway</html>", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	RS_HttpMapError( 503, NULL, qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpMapError( 404, "", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	RS_HttpMapError( 418, "{}", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	RS_HttpMapError( 403, "nope", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_DENIED );
	RS_HttpMapError( 429, "slow down", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_RATE_LIMITED );
	RS_HttpMapError( 401, "x", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpMapError( 302, "", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
	// an unknown code with a usable status
	RS_HttpMapError( 400, ERRBODY( "weird" ), qfalse, &err );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	// wrong types in the error document
	RS_HttpMapError( 503, "{\"error\":{\"code\":5}}", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpMapError( 403, "{\"error\":\"x\"}", qfalse, &err );
	CHECK_INT( err.code, RS_ERR_DENIED );
	// text of the API server: no control characters in the log text, bounded
	RS_HttpMapError( 400, "{\"error\":{\"code\":\"bad_request\",\"text\":\"a\\nb\\u00e9\\ud83d\\ude00\"}}", qfalse, &err );
	CHECK( strchr( err.text, '\n' ) == NULL );
#undef ERRBODY
}


static void TestBackoff( void ) {
	CHECK_INT( RS_HttpBackoffSeconds( 1, 0 ), 1 );
	CHECK_INT( RS_HttpBackoffSeconds( 2, 0 ), 2 );
	CHECK_INT( RS_HttpBackoffSeconds( 3, 0 ), 4 );
	CHECK_INT( RS_HttpBackoffSeconds( 6, 0 ), 32 );
	CHECK_INT( RS_HttpBackoffSeconds( 7, 0 ), 60 );
	CHECK_INT( RS_HttpBackoffSeconds( 50, 0 ), 60 );
	// the jitter adds at most 50 %
	CHECK( RS_HttpBackoffSeconds( 3, 12345 ) >= 4 && RS_HttpBackoffSeconds( 3, 12345 ) <= 6 );
	CHECK( RS_HttpBackoffSeconds( 50, 999999 ) >= 60 && RS_HttpBackoffSeconds( 50, 999999 ) <= 90 );
}


static void TestUrl( void ) {
	rs_http_config_t	cfg;

	memset( &cfg, 0, sizeof( cfg ) );
	Q_strncpyz( cfg.keyFile, key_path, sizeof( cfg.keyFile ) );
	RS_HttpSetClock( MockClock );
	RS_HttpSetRandom( MockRandom );

	RS_HttpShutdown();
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	RS_HttpShutdown();
	CHECK( StartSession( "https://q3df.org/api/ingame/" ) );
	RS_HttpShutdown();
	CHECK( StartSession( "http://127.0.0.1:8000/api/ingame" ) );
	RS_HttpShutdown();
	CHECK( StartSession( "http://localhost/api/ingame" ) );
	RS_HttpShutdown();
	CHECK( !StartSession( "http://q3df.org/api/ingame" ) );				// plain http only for localhost
	CHECK( !StartSession( "http://localhost.evil.org/api/ingame" ) );
	CHECK( !StartSession( "ftp://q3df.org/api" ) );
	CHECK( !StartSession( "q3df.org/api" ) );
	CHECK( !StartSession( "https://user:pw@q3df.org/api" ) );				// credentials in the URL
	CHECK( !StartSession( "https://q3df.org/api?x=1" ) );
	CHECK( !StartSession( "https://q3df.org/a b" ) );
	CHECK( !StartSession( "https:///api" ) );
	CHECK( !StartSession( "" ) );
	RS_HttpShutdown();
}


static void TestRegister( void ) {
	rs_err_t		err;
	rs_http_info_t	info;

	// approved: token, server id, schedule
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_UNREGISTERED );
	CHECK_INT( info.serverId, 0 );
	CHECK( RS_HttpDue() );
	CHECK_INT( RS_HttpTakeTrigger(), RS_HTTP_TRIGGER_START );

	MockAdd( 200, APPROVED1 );
	CHECK( RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( mock_seen_count, 1 );
	CHECK_STR( mock_seen[0].url, "https://q3df.org/api/ingame/register-server" );
	CHECK_STR( mock_seen[0].method, "POST" );
	CHECK( mock_seen[0].hasSignature );
	CHECK_STR( mock_seen[0].timestamp, "1795900000" );
	CHECK( strstr( mock_seen[0].body, "\"trigger\":\"start\"" ) != NULL );
	CHECK( mock_seen[0].bearer[0] == '\0' );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_APPROVED );
	CHECK_INT( info.serverId, 7 );
	CHECK_INT( info.tokenAgeSeconds, 0 );
	CHECK_INT( info.tokenValidSeconds, 120 );
	CHECK_INT( info.failures, 0 );
	CHECK( !RS_HttpDue() );
	// 30 s + random 0..30 s
	CHECK( RS_HttpNextDue() >= mock_now + 30 && RS_HttpNextDue() <= mock_now + 60 );
	// the trigger after the start is the heartbeat, a map change is reported once
	CHECK_INT( RS_HttpTakeTrigger(), RS_HTTP_TRIGGER_HEARTBEAT );
	RS_HttpMapChanged();
	// pushed at once, at most once per 5 s: the last call was now
	CHECK( !RS_HttpDue() );
	CHECK( RS_HttpNextDue() == mock_now + 5 );
	mock_now += 5;
	CHECK( RS_HttpDue() );
	mock_now -= 5;
	CHECK_INT( RS_HttpTakeTrigger(), RS_HTTP_TRIGGER_MAP_CHANGE );
	CHECK_INT( RS_HttpTakeTrigger(), RS_HTTP_TRIGGER_HEARTBEAT );

	// the same token again: age keeps counting from the first issue
	mock_now += 40;
	MockAdd( 200, APPROVED1 );
	CHECK( RS_HttpRegister( RS_HTTP_TRIGGER_HEARTBEAT, &err ) );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.tokenAgeSeconds, 40 );
	CHECK_INT( info.tokenValidSeconds, 120 );

	// a new token (the API server issued one after the 24 hour cap): the age restarts
	mock_now += 40;
	MockAdd( 200, APPROVED2 );
	CHECK( RS_HttpRegister( RS_HTTP_TRIGGER_HEARTBEAT, &err ) );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.tokenAgeSeconds, 0 );

	// pending: 202, no token, retry_after honoured, a second call inside the window does not hit the network
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 202, "{\"status\":\"pending\",\"fingerprint\":\"56475aa7\",\"retry_after\":60,\"server_time\":1795900000}" );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_PENDING );
	CHECK_INT( info.tokenAgeSeconds, -1 );
	CHECK_INT( info.nextDueSeconds, 60 );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_HEARTBEAT, &err ) );
	CHECK_INT( mock_seen_count, 1 );
	mock_now += 61;
	MockAdd( 200, APPROVED1 );
	CHECK( RS_HttpRegister( RS_HTTP_TRIGGER_HEARTBEAT, &err ) );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_APPROVED );

	// reapproval
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 202, "{\"status\":\"reapproval_pending\",\"fingerprint\":\"56475aa7\",\"retry_after\":30,\"server_time\":1795900000}" );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_REAPPROVAL );

	// rejected: DENIED, one call per 5 minutes
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 403, "{\"error\":{\"code\":\"rejected\",\"text\":\"no\"}}" );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( err.code, RS_ERR_DENIED );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_DENIED );
	CHECK_STR( info.denyCode, "rejected" );
	CHECK_INT( info.nextDueSeconds, RS_HTTP_DENIED_RETRY_S );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_HEARTBEAT, &err ) );
	CHECK_INT( err.code, RS_ERR_DENIED );
	CHECK_INT( mock_seen_count, 1 );

	// queue_full: Retry-After 300 wins over the backoff
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAddFull( 503, "{\"error\":{\"code\":\"queue_full\",\"text\":\"full\"}}", 300, 0 );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.nextDueSeconds, 300 );
	CHECK_INT( info.failures, 1 );

	// connection failure: exponential backoff 1, 2, 4 s (plus jitter)
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAddFail( "connect failed" );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpGetInfo( &info );
	CHECK( info.nextDueSeconds >= 1 && info.nextDueSeconds <= 2 );
	CHECK( RS_HttpIsDown() );
	mock_now += 3;
	MockAddFail( "connect failed" );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_HEARTBEAT, &err ) );
	RS_HttpGetInfo( &info );
	CHECK( info.nextDueSeconds >= 2 && info.nextDueSeconds <= 3 );
	CHECK_INT( info.failures, 2 );

	// a clock skew: one immediate repeat with the clock of the Date header
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAddFull( 401, "{\"error\":{\"code\":\"timestamp_skew\",\"text\":\"skew\"}}", 0, 1795900500 );
	MockAdd( 200, APPROVED1 );
	CHECK( RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( mock_seen_count, 2 );
	CHECK_STR( mock_seen[0].timestamp, "1795900000" );
	CHECK_STR( mock_seen[1].timestamp, "1795900500" );
	// two skews in a row: no endless loop
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAddFull( 401, "{\"error\":{\"code\":\"timestamp_skew\",\"text\":\"skew\"}}", 0, 1795900500 );
	MockAddFull( 401, "{\"error\":{\"code\":\"timestamp_skew\",\"text\":\"skew\"}}", 0, 1795900500 );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( mock_seen_count, 2 );
	// bad signature, replay: backoff, never approved
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 401, "{\"error\":{\"code\":\"bad_signature\",\"text\":\"x\"}}" );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_ERROR );
}


// hostile approval answers: nothing of them is adopted
static void TestRegisterHostile( void ) {
	static const char *const bad[] = {
		"{}",
		"[]",
		"not json",
		"{\"status\":\"approved\"}",
		// token too short
		"{\"status\":\"approved\",\"server_id\":7,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_A\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		// header injection in the token
		"{\"status\":\"approved\",\"server_id\":7,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\\r\\nX\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		// server id out of range, huge, negative, fractional, a string
		"{\"status\":\"approved\",\"server_id\":0,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		"{\"status\":\"approved\",\"server_id\":1e999,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		"{\"status\":\"approved\",\"server_id\":99999999999,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		"{\"status\":\"approved\",\"server_id\":-4,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		"{\"status\":\"approved\",\"server_id\":1.5,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		"{\"status\":\"approved\",\"server_id\":\"7\",\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		// a window of a day, a heartbeat of 0
		"{\"status\":\"approved\",\"server_id\":7,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":86400,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		"{\"status\":\"approved\",\"server_id\":7,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":0,\"heartbeat_max\":60}",
		// wrong status text, bad fingerprint
		"{\"status\":\"pending\",\"server_id\":7,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		"{\"status\":\"approved\",\"server_id\":7,\"fingerprint\":\"zzzzzzzz\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_expires_in\":120,\"heartbeat_min\":30,\"heartbeat_max\":60}",
		// truncated
		"{\"status\":\"approved\",\"server_id\":7,\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"token_exp",
		NULL
	};
	int				i;
	rs_err_t		err;
	rs_http_info_t	info;

	for ( i = 0; bad[i] != NULL; i++ ) {
		CHECK( StartSession( "https://q3df.org/api/ingame" ) );
		MockAdd( 200, bad[i] );
		CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
		CHECK_INT( err.code, RS_ERR_INTERNAL );
		RS_HttpGetInfo( &info );
		CHECK( info.state != RS_HTTP_STATE_APPROVED );
		CHECK_INT( info.tokenAgeSeconds, -1 );
		CHECK_INT( info.serverId, 0 );
	}
	// a pending answer with a missing or out of range retry_after
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 202, "{\"status\":\"pending\",\"fingerprint\":\"56475aa7\",\"retry_after\":0}" );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 202, "{\"status\":\"approved\",\"fingerprint\":\"56475aa7\",\"retry_after\":10}" );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
}


static void TestCall( void ) {
	rs_err_t		err;
	char			*out;
	rs_http_info_t	info;

	CHECK( StartSession( "https://q3df.org/api/ingame" ) );

	// no token yet: the call registers first (snapshot is set), then runs
	MockAdd( 200, APPROVED1 );
	MockAdd( 200, "{\"count\":3,\"record\":4000}" );
	CHECK( RS_HttpCall( "POST", "/rank/stats", "{\"map\":\"st1\"}", qfalse, &out, &err ) );
	CHECK_STR( out, "{\"count\":3,\"record\":4000}" );
	free( out );
	CHECK_INT( mock_seen_count, 2 );
	CHECK_STR( mock_seen[1].url, "https://q3df.org/api/ingame/rank/stats" );
	CHECK_STR( mock_seen[1].bearer, TOKEN1 );
	CHECK_STR( mock_seen[1].body, "{\"map\":\"st1\"}" );
	CHECK_STR( mock_seen[1].method, "POST" );

	// a GET
	MockAdd( 200, "{\"api\":1}" );
	CHECK( RS_HttpCall( "GET", "/ping", NULL, qfalse, &out, &err ) );
	free( out );
	CHECK_STR( mock_seen[2].method, "GET" );
	CHECK_STR( mock_seen[2].url, "https://q3df.org/api/ingame/ping" );

	// 401: re-register, then the call once more with the new token
	MockAdd( 401, "{\"error\":{\"code\":\"token_expired\",\"text\":\"x\"}}" );
	MockAdd( 200, APPROVED2 );
	MockAdd( 200, "{\"ok\":true}" );
	CHECK( RS_HttpCall( "POST", "/login/cancel", "{\"id\":1}", qfalse, &out, &err ) );
	free( out );
	CHECK_INT( mock_seen_count, 6 );
	CHECK_STR( mock_seen[3].bearer, TOKEN1 );
	CHECK_STR( mock_seen[4].url, "https://q3df.org/api/ingame/register-server" );
	CHECK_STR( mock_seen[5].bearer, TOKEN2 );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.reregisters, 1 );

	// a second 401: UNAVAILABLE, no loop
	MockAdd( 401, "{\"error\":{\"code\":\"token_unknown\",\"text\":\"x\"}}" );
	MockAdd( 200, APPROVED1 );
	MockAdd( 401, "{\"error\":{\"code\":\"token_unknown\",\"text\":\"x\"}}" );
	CHECK( !RS_HttpCall( "POST", "/time", "{}", qfalse, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( out == NULL );
	CHECK_INT( mock_seen_count, 9 );

	// 404 / 400 answers are mapped, the token stays
	MockAdd( 200, "{}" );	// (the next call finds TOKEN1 usable)
	CHECK( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	free( out );
	MockAdd( 400, "{\"error\":{\"code\":\"bad_request\",\"text\":\"bad field\"}}" );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	MockAdd( 501, "{\"error\":{\"code\":\"unconfigured\",\"text\":\"no table\"}}" );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_UNCONFIGURED );
	MockAdd( 429, "{\"error\":{\"code\":\"rate_limited\",\"text\":\"slow\"}}" );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_RATE_LIMITED );
	MockAdd( 429, "{\"error\":{\"code\":\"rate_limited\",\"text\":\"slow\"}}" );
	CHECK( !RS_HttpCall( "POST", "/records/submit", "{}", qtrue, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_APPROVED );

	// an oversize answer is refused
	{
		mock_answer_t *a;

		MockAdd( 200, "x" );
		a = &mock_answers[mock_answer_count - 1];
		a->tooLarge = qtrue;
		CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
		CHECK_INT( err.code, RS_ERR_INTERNAL );
	}

	// a request body above the API limit never leaves the server
	{
		char	*big = (char *)malloc( RS_HTTP_MAX_REQUEST_BODY + 10 );
		int		before = mock_seen_count;

		memset( big, 'a', RS_HTTP_MAX_REQUEST_BODY + 9 );
		big[RS_HTTP_MAX_REQUEST_BODY + 9] = '\0';
		CHECK( !RS_HttpCall( "POST", "/x", big, qfalse, &out, &err ) );
		CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
		CHECK_INT( mock_seen_count, before );
		free( big );
	}
}


static void TestCallDenied( void ) {
	rs_err_t		err;
	char			*out;
	rs_http_info_t	info;

	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 200, APPROVED1 );
	MockAdd( 403, "{\"error\":{\"code\":\"disabled\",\"text\":\"off\"}}" );
	CHECK( !RS_HttpCall( "POST", "/time", "{}", qfalse, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_DENIED );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_DENIED );
	CHECK_STR( info.denyCode, "disabled" );
	CHECK_INT( info.tokenAgeSeconds, -1 );
	// the next calls do not hit the network until the 5 minutes are over
	{
		int before = mock_seen_count;

		CHECK( !RS_HttpCall( "POST", "/time", "{}", qfalse, &out, &err ) );
		CHECK_INT( err.code, RS_ERR_DENIED );
		CHECK_INT( mock_seen_count, before );
	}
	// after the delay a register call goes out; the admin enabled the server again
	mock_now += RS_HTTP_DENIED_RETRY_S + 1;
	MockAdd( 200, APPROVED1 );
	MockAdd( 200, "{}" );
	CHECK( RS_HttpCall( "POST", "/time", "{}", qfalse, &out, &err ) );
	free( out );
	RS_HttpGetInfo( &info );
	CHECK_INT( info.state, RS_HTTP_STATE_APPROVED );
}


static void TestCallTokenAge( void ) {
	rs_err_t	err;
	char		*out;

	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 200, APPROVED1 );
	MockAdd( 200, "{}" );
	CHECK( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	free( out );
	CHECK_INT( mock_seen_count, 2 );

	// the heartbeats keep the window open for a day: no extra register call
	mock_now += 60;
	MockAdd( 200, APPROVED1 );
	CHECK( RS_HttpRegister( RS_HTTP_TRIGGER_HEARTBEAT, &err ) );
	MockAdd( 200, "{}" );
	CHECK( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	free( out );
	CHECK_INT( mock_seen_count, 4 );

	// no heartbeat for more than the window: the call registers first
	mock_now += 500;
	MockAdd( 200, APPROVED2 );
	MockAdd( 200, "{}" );
	CHECK( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	free( out );
	CHECK_INT( mock_seen_count, 6 );
	CHECK_STR( mock_seen[5].bearer, TOKEN2 );

	// a token of more than 24 hours is never sent, even when the heartbeats kept it alive
	{
		int i;

		for ( i = 0; i < 24 * 60; i++ ) {
			mock_now += 60;
			MockAdd( 200, APPROVED2 );
			CHECK( RS_HttpRegister( RS_HTTP_TRIGGER_HEARTBEAT, &err ) );
			mock_next = mock_answer_count = 0;
			mock_seen_count = 0;
		}
	}
	mock_now += 60;
	MockAdd( 200, APPROVED1 );
	MockAdd( 200, "{}" );
	CHECK( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	free( out );
	CHECK_INT( mock_seen_count, 2 );
	CHECK_STR( mock_seen[0].url, "https://q3df.org/api/ingame/register-server" );
	CHECK_STR( mock_seen[1].bearer, TOKEN1 );
}


static void TestBreaker( void ) {
	rs_err_t	err;
	char		*out;

	CHECK( StartSession( "https://q3df.org/api/ingame" ) );
	MockAdd( 200, APPROVED_LONG );
	MockAddFail( "timed out" );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( !err.limited );		// a connection error is retried without a limit
	CHECK( RS_HttpIsDown() );
	CHECK_INT( RS_HttpDownSeconds(), 0 );

	// fail fast: no request while the window is open
	{
		int before = mock_seen_count;

		mock_now += 3;
		CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
		CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
		CHECK_INT( mock_seen_count, before );
		CHECK_INT( RS_HttpDownSeconds(), 3 );
	}
	// one probe after the delay; a failure keeps it open, a success closes it
	mock_now += RS_HTTP_BREAKER_DELAY_S;
	MockAddFail( "timed out" );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK( RS_HttpIsDown() );
	mock_now += RS_HTTP_BREAKER_DELAY_S;
	MockAdd( 200, "{}" );
	CHECK( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	free( out );
	CHECK( !RS_HttpIsDown() );

	// a 503 with Retry-After holds the breaker at least that long
	MockAddFull( 503, "{\"error\":{\"code\":\"unavailable\",\"text\":\"db\"}}", 30, 0 );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	CHECK( RS_HttpIsDown() );
	{
		int before = mock_seen_count;

		mock_now += RS_HTTP_BREAKER_DELAY_S + 1;
		CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
		CHECK_INT( mock_seen_count, before );		// 30 s were asked for
		mock_now += 25;
		MockAdd( 200, "{}" );
		CHECK( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
		free( out );
		CHECK( !RS_HttpIsDown() );
	}

	// a 500 without a body (proxy page) trips it, a 501 does not
	MockAdd( 502, "<html>" );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK( RS_HttpIsDown() );
	mock_now += 100;
	MockAdd( 501, "{\"error\":{\"code\":\"unconfigured\",\"text\":\"x\"}}" );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK( RS_HttpIsDown() );		// still down from the 502 until a 200 closes it
	mock_now += 100;
	MockAdd( 200, "{}" );
	CHECK( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	free( out );
	CHECK( !RS_HttpIsDown() );
	MockAdd( 501, "{\"error\":{\"code\":\"unconfigured\",\"text\":\"x\"}}" );
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK( !RS_HttpIsDown() );
}


/* ---- worker threads: one token, one re-register ------------------------------------------ */

// a thread safe transport of its own: the token of generation 1 or 2 is the valid one,
// the other is refused with a 401 (the API server revoked it)
static pthread_mutex_t	thread_mock_lock = PTHREAD_MUTEX_INITIALIZER;
static int				thread_gen = 1;
static int				thread_register_calls;
static int				thread_data_calls;
static int				thread_401s;

static qboolean ThreadTransport( const rs_http_request_t *req, rs_http_response_t *resp ) {
	const char *tokenNow;
	const char *answer;

	pthread_mutex_lock( &thread_mock_lock );
	tokenNow = thread_gen == 1 ? TOKEN1 : TOKEN2;
	if ( strstr( req->url, "/register-server" ) != NULL ) {
		thread_register_calls++;
		answer = thread_gen == 1 ? APPROVED1 : APPROVED2;
		resp->status = 200;
	} else {
		thread_data_calls++;
		if ( req->bearer == NULL || strcmp( req->bearer, tokenNow ) != 0 ) {
			thread_401s++;
			answer = "{\"error\":{\"code\":\"token_unknown\",\"text\":\"x\"}}";
			resp->status = 401;
		} else {
			answer = "{\"ok\":true}";
			resp->status = 200;
		}
	}
	resp->body = strdup( answer );
	resp->bodyLen = (int)strlen( answer );
	pthread_mutex_unlock( &thread_mock_lock );
	return qtrue;
}

typedef struct thread_job_s {
	int	ok;
	int	failed;
} thread_job_t;

static void *ThreadWorker( void *arg ) {
	thread_job_t	*job = (thread_job_t *)arg;
	int				i;

	for ( i = 0; i < 200; i++ ) {
		rs_err_t	err;
		char		*out = NULL;

		if ( RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) ) {
			job->ok++;
			free( out );
		} else {
			job->failed++;
		}
	}
	return NULL;
}

static void TestThreads( void ) {
	rs_http_config_t	cfg;
	rs_http_snapshot_t	snap;
	pthread_t			threads[8];
	thread_job_t		jobs[8];
	rs_err_t			err;
	int					i;
	int					total = 0;

	RS_HttpShutdown();
	unlink( key_path );
	memset( &cfg, 0, sizeof( cfg ) );
	Q_strncpyz( cfg.url, "https://q3df.org/api/ingame", sizeof( cfg.url ) );
	Q_strncpyz( cfg.keyFile, key_path, sizeof( cfg.keyFile ) );
	mock_now = 1795900000;
	RS_HttpSetClock( MockClock );
	RS_HttpSetRandom( MockRandom );
	CHECK( RS_HttpInit( &cfg, ThreadTransport ) );
	FillSnapshot( &snap );
	RS_HttpSetSnapshot( &snap );
	thread_gen = 1;
	CHECK( RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );

	memset( jobs, 0, sizeof( jobs ) );
	for ( i = 0; i < 8; i++ ) {
		CHECK( pthread_create( &threads[i], NULL, ThreadWorker, &jobs[i] ) == 0 );
	}
	// the API server revokes the token while the workers run
	for ( ;; ) {
		int calls;

		pthread_mutex_lock( &thread_mock_lock );
		calls = thread_data_calls;
		if ( calls >= 400 ) {
			thread_gen = 2;
		}
		pthread_mutex_unlock( &thread_mock_lock );
		if ( calls >= 400 ) {
			break;
		}
		usleep( 20 );
	}
	for ( i = 0; i < 8; i++ ) {
		pthread_join( threads[i], NULL );
		total += jobs[i].ok;
		CHECK_INT( jobs[i].failed, 0 );
	}
	CHECK_INT( total, 8 * 200 );
	// the register calls: the first one plus one per revoked token, not one per thread
	CHECK( thread_register_calls >= 2 && thread_register_calls <= 3 );
	CHECK( thread_401s >= 1 && thread_401s <= 8 );
	RS_HttpShutdown();
}


static void TestNotInitialised( void ) {
	rs_err_t	err;
	char		*out;

	RS_HttpShutdown();
	CHECK( !RS_HttpCall( "POST", "/x", "{}", qfalse, &out, &err ) );
	CHECK_INT( err.code, RS_ERR_UNCONFIGURED );
	CHECK( !RS_HttpRegister( RS_HTTP_TRIGGER_START, &err ) );
	CHECK( !RS_HttpDue() );
}


int main( void ) {
	const char	*base = getenv( "TMPDIR" );

	snprintf( test_dir, sizeof( test_dir ), "%s/rs_http_test_XXXXXX", base != NULL && base[0] != '\0' ? base : "/tmp" );
	if ( mkdtemp( test_dir ) == NULL ) {
		printf( "cannot make a temporary directory\n" );
		return 1;
	}
	snprintf( key_path, sizeof( key_path ), "%s/rs_server.key", test_dir );

	TestUtf8();
	TestVector();
	TestDate();
	TestKeyFile();
	TestErrorMapping();
	TestBackoff();
	TestUrl();
	TestRegister();
	TestRegisterHostile();
	TestCall();
	TestCallDenied();
	TestCallTokenAge();
	TestBreaker();
	TestThreads();
	TestNotInitialised();
	RS_HttpShutdown();

	unlink( key_path );
	rmdir( test_dir );
	printf( "http unit test: %d checks, %d failed\n", tests_run, tests_failed );
	return tests_failed != 0;
}
