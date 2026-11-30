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
// test_login.c -- unit test of the pure helpers of rs_login.c
//
// Code generation (alphabet, rejection sampling, format), the normalisation of
// a typed code, the player name of the confirm page, the per-IP start limiter
// with its server cap and eviction and the cleanup interval.  No engine and no
// backend, rs_login.c only needs q_shared.c.
// It is built by tests/unit/run_unit.sh.

#include "../../code/recordsystem/rs_login.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// q_shared.c references these three; rs_login.c never reaches them
void QDECL Com_Printf( const char *fmt, ... ) {
	(void)fmt;
}

void NORETURN FORMAT_PRINTF(2, 3) QDECL Com_Error( errorParm_t level, const char *fmt, ... ) {
	(void)level;
	(void)fmt;
	abort();
}

float Q_atof( const char *str ) {
	return (float)atof( str );
}

static int tests_run;
static int tests_failed;

#define CHECK( condition ) do { \
	tests_run++; \
	if ( !( condition ) ) { \
		tests_failed++; \
		printf( "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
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

#define CHECK_INT( actual, wanted ) do { \
	int check_actual = ( actual ); \
	int check_wanted = ( wanted ); \
	tests_run++; \
	if ( check_actual != check_wanted ) { \
		tests_failed++; \
		printf( "FAIL %s:%d: %d != %d\n", __FILE__, __LINE__, check_actual, check_wanted ); \
	} \
} while ( 0 )


static void test_alphabet_and_mapping( void ) {
	byte	bytes[8];
	char	code[RS_LOGIN_CODE_LEN + 1];
	int		used;
	int		i;
	int		c;

	for ( c = 0; c < RS_LOGIN_ALPHABET_LEN; c++ ) {
		memset( bytes, c, sizeof( bytes ) );
		used = -1;
		CHECK( RS_LoginCodeFromBytes( bytes, sizeof( bytes ), code, sizeof( code ), &used ) == qtrue );
		CHECK_INT( used, RS_LOGIN_CODE_LEN );
		CHECK_INT( (int)strlen( code ), RS_LOGIN_CODE_LEN );
		for ( i = 0; i < RS_LOGIN_CODE_LEN; i++ ) {
			CHECK( code[i] == RS_LOGIN_ALPHABET[c] );
		}
	}

	// every character of the alphabet can come out, no byte maps outside it
	memset( bytes, 30, sizeof( bytes ) );
	CHECK( RS_LoginCodeFromBytes( bytes, sizeof( bytes ), code, sizeof( code ), &used ) == qtrue );
	for ( i = 0; i < RS_LOGIN_CODE_LEN; i++ ) {
		CHECK( strchr( RS_LOGIN_ALPHABET, code[i] ) != NULL );
	}
}


static void test_rejection_sampling( void ) {
	byte	bytes[16];
	char	code[RS_LOGIN_CODE_LEN + 1];
	int		used;

	// 224 and above are rejected, the accepted bytes 0..223 fill the code
	memset( bytes, 255, sizeof( bytes ) );
	bytes[7] = 0;
	bytes[8] = 1;
	bytes[9] = 2;
	bytes[10] = 3;
	bytes[11] = 4;
	bytes[12] = 5;
	bytes[13] = 6;
	bytes[14] = 7;
	used = 0;
	CHECK( RS_LoginCodeFromBytes( bytes, sizeof( bytes ), code, sizeof( code ), &used ) == qtrue );
	CHECK_STR( code, "23456789" );
	CHECK_INT( used, 15 );
}


static void test_code_short( void ) {
	byte	bytes[8];
	char	code[RS_LOGIN_CODE_LEN + 1];
	int		used;

	// fewer accepted bytes than a complete code
	memset( bytes, 255, sizeof( bytes ) );
	used = 0;
	CHECK( RS_LoginCodeFromBytes( bytes, 0, code, sizeof( code ), &used ) == qfalse );
	CHECK_STR( code, "" );
	CHECK_INT( used, 0 );

	bytes[0] = 'a';
	CHECK( RS_LoginCodeFromBytes( bytes, 1, code, sizeof( code ), &used ) == qfalse );
	CHECK_INT( used, 1 );
}


static void test_normalize( void ) {
	char out[RS_LOGIN_CODE_LEN + 1];

	CHECK( RS_LoginCodeNormalize( "2345-6789", out, sizeof( out ) ) == qtrue );
	// the display form must not survive normalisation, only its characters
	CHECK_STR( out, "23456789" );

	CHECK( RS_LoginCodeNormalize( " 2345 6789 ", out, sizeof( out ) ) == qtrue );
	CHECK_STR( out, "23456789" );

	CHECK( RS_LoginCodeNormalize( "abcdefgh", out, sizeof( out ) ) == qtrue );
	CHECK_STR( out, "ABCDEFGH" );

	// 0/O/1/I/L are not in the alphabet, a code is exactly 8 characters
	CHECK( RS_LoginCodeNormalize( "0045-6789", out, sizeof( out ) ) == qfalse );
	CHECK( RS_LoginCodeNormalize( "2345-678", out, sizeof( out ) ) == qfalse );
	CHECK( RS_LoginCodeNormalize( "2345-67899", out, sizeof( out ) ) == qfalse );
	CHECK( RS_LoginCodeNormalize( "", out, sizeof( out ) ) == qfalse );
	CHECK( RS_LoginCodeNormalize( NULL, out, sizeof( out ) ) == qfalse );
	CHECK( RS_LoginCodeNormalize( "2345-6789", out, 4 ) == qfalse );
}


static void test_display( void ) {
	char out[RS_LOGIN_CODE_LEN + 2];

	RS_LoginCodeDisplay( "23456789", out, sizeof( out ) );
	CHECK_STR( out, "2345-6789" );
	RS_LoginCodeDisplay( "2345-6789", out, sizeof( out ) );
	CHECK_STR( out, "2345-6789" );
	RS_LoginCodeDisplay( "abcdefgh", out, sizeof( out ) );
	CHECK_STR( out, "ABCD-EFGH" );

	RS_LoginCodeDisplay( "00456789", out, sizeof( out ) );
	CHECK_STR( out, "" );
	// a display form needs room for the hyphen
	RS_LoginCodeDisplay( "23456789", out, 9 );
	CHECK_STR( out, "" );
}


static void test_player_name( void ) {
	char out[RS_LOGIN_PLAYER_NAME_LEN + 1];
	char longname[80];

	RS_LoginPlayerName( "^1alpha^7", out, sizeof( out ) );
	CHECK_STR( out, "alpha" );

	// broken colour: the caret and the character after it are dropped
	RS_LoginPlayerName( "a^xb", out, sizeof( out ) );
	CHECK_STR( out, "ab" );

	// quote characters are part of the name, the backend escapes them
	RS_LoginPlayerName( "rs_bot'e2e", out, sizeof( out ) );
	CHECK_STR( out, "rs_bot'e2e" );

	// only printable ASCII is stored
	RS_LoginPlayerName( "a\tb\nc\x01" "d\xe9", out, sizeof( out ) );
	CHECK_STR( out, "abcd" );

	// cut to 32 characters, the rest of the name is dropped
	memset( longname, 'x', sizeof( longname ) - 1 );
	longname[sizeof( longname ) - 1] = '\0';
	RS_LoginPlayerName( longname, out, sizeof( out ) );
	CHECK_INT( (int)strlen( out ), RS_LOGIN_PLAYER_NAME_LEN );

	RS_LoginPlayerName( "", out, sizeof( out ) );
	CHECK_STR( out, "" );
}


static void test_limiter( void ) {
	rs_login_limits_t limits;
	int i;

	memset( &limits, 0, sizeof( limits ) );

	// first start accepted, the same second is too fast
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1000 ), RS_LOGIN_START_ALLOWED );
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1000 ), RS_LOGIN_START_TOO_SOON );
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1004 ), RS_LOGIN_START_TOO_SOON );
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1005 ), RS_LOGIN_START_ALLOWED );

	// starts 2..5 within the window, the sixth is refused
	for ( i = 0; i < 3; i++ ) {
		CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1010 + i * 5 ), RS_LOGIN_START_ALLOWED );
	}
	// a used up window answers "too many" even inside the 5 s interval, the
	// player must not be told "too fast" for an exhausted ip
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1021 ), RS_LOGIN_START_TOO_MANY );
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1025 ), RS_LOGIN_START_TOO_MANY );
	// still refused just before the first start leaves the window
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1000 + RS_LOGIN_START_WINDOW - 1 ), RS_LOGIN_START_TOO_MANY );
	// once the first one is 10 minutes old, the ip may start again
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 1000 + RS_LOGIN_START_WINDOW ), RS_LOGIN_START_ALLOWED );

	// another address has its own history
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.2", 1025 ), RS_LOGIN_START_ALLOWED );

	// a rejected start is not recorded
	memset( &limits, 0, sizeof( limits ) );
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 5000 ), RS_LOGIN_START_ALLOWED );
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 5001 ), RS_LOGIN_START_TOO_SOON );
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.1", 5005 ), RS_LOGIN_START_ALLOWED );

	// a slot without an address cannot be limited and never crashes the game
	CHECK_INT( RS_LoginLimitTry( NULL, "10.0.0.3", 6000 ), RS_LOGIN_START_ALLOWED );
	CHECK_INT( RS_LoginLimitTry( &limits, NULL, 6000 ), RS_LOGIN_START_ALLOWED );
	CHECK_INT( RS_LoginLimitTry( &limits, "", 6000 ), RS_LOGIN_START_ALLOWED );
}


static void test_limiter_survives_reconnect( void ) {
	rs_login_limits_t limits;
	int i;

	memset( &limits, 0, sizeof( limits ) );

	// The limiter is keyed by the bare ip and lives outside rs_client_t, which
	// RS_ClientConnect(), RS_ClientDisconnect() and RS_ClientInvalidate() clear
	// with a memset.  Something a slot reset can clear cannot be part of it, so
	// the five starts of one connection are still used up here.
	for ( i = 0; i < RS_LOGIN_START_MAX; i++ ) {
		CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.7", 7000 + i * RS_LOGIN_START_INTERVAL ),
			RS_LOGIN_START_ALLOWED );
	}
	// the same ip on a fresh connection (a new slot, a new client number)
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.7", 7000 + RS_LOGIN_START_MAX * RS_LOGIN_START_INTERVAL ),
		RS_LOGIN_START_TOO_MANY );
	// still refused a minute later, only the 10 minute window frees it
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.7", 7060 ), RS_LOGIN_START_TOO_MANY );
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.7", 7000 + RS_LOGIN_START_WINDOW ),
		RS_LOGIN_START_ALLOWED );
	// and the address of another player is not affected
	CHECK_INT( RS_LoginLimitTry( &limits, "10.0.0.8", 7060 ), RS_LOGIN_START_ALLOWED );
}


static void test_limiter_eviction( void ) {
	rs_login_limits_t limits;
	char ip[32];
	int i;
	int now = 100;

	memset( &limits, 0, sizeof( limits ) );

	// one start per ip fills the table; 5 s apart keeps the per ip interval and
	// the server cap of a minute out of the way
	for ( i = 0; i < RS_LOGIN_IP_MAX; i++ ) {
		snprintf( ip, sizeof( ip ), "10.1.0.%i", i );
		now += RS_LOGIN_START_INTERVAL;
		CHECK_INT( RS_LoginLimitTry( &limits, ip, now ), RS_LOGIN_START_ALLOWED );
	}

	// the table is full: the ip that started longest ago loses its entry
	now += RS_LOGIN_START_INTERVAL;
	CHECK_INT( RS_LoginLimitTry( &limits, "10.1.0.200", now ), RS_LOGIN_START_ALLOWED );
	// so that ip may start again at once, its history is gone
	CHECK_INT( RS_LoginLimitTry( &limits, "10.1.0.0", now ), RS_LOGIN_START_ALLOWED );
	// the entry that just started kept its own history
	CHECK_INT( RS_LoginLimitTry( &limits, "10.1.0.200", now ), RS_LOGIN_START_TOO_SOON );
}


static void test_limiter_server_cap( void ) {
	rs_login_limits_t limits;
	char ip[32];
	int round;
	int i;
	int base = 2000;

	memset( &limits, 0, sizeof( limits ) );

	// 30 starts of the whole server, spread over six addresses that each stay
	// below their own 5 starts
	for ( round = 0; round < RS_LOGIN_START_MAX; round++ ) {
		for ( i = 0; i < RS_LOGIN_SERVER_START_MAX / RS_LOGIN_START_MAX; i++ ) {
			snprintf( ip, sizeof( ip ), "10.2.%i.%i", round, i + 1 );
			CHECK_INT( RS_LoginLimitTry( &limits, ip, base + round * RS_LOGIN_START_INTERVAL + i ),
				RS_LOGIN_START_ALLOWED );
		}
	}

	// the next start of an address that never started is refused by the server
	CHECK_INT( RS_LoginLimitTry( &limits, "10.2.9.9", base + 26 ), RS_LOGIN_START_SERVER_LIMIT );
	// just before the minute is over
	CHECK_INT( RS_LoginLimitTry( &limits, "10.2.9.9", base + RS_LOGIN_SERVER_START_WINDOW - 1 ),
		RS_LOGIN_START_SERVER_LIMIT );
	// after the minute the server has budget again
	CHECK_INT( RS_LoginLimitTry( &limits, "10.2.9.9", base + RS_LOGIN_SERVER_START_WINDOW + 1 ),
		RS_LOGIN_START_ALLOWED );
}


static void test_cleanup_interval( void ) {
	// never cleaned
	CHECK( RS_LoginCleanupDue( 0, 1000 ) == qtrue );
	// just cleaned, the next one is a minute later
	CHECK( RS_LoginCleanupDue( 1000, 1000 ) == qfalse );
	CHECK( RS_LoginCleanupDue( 1000, 1000 + RS_LOGIN_CLEANUP_INTERVAL - 1 ) == qfalse );
	CHECK( RS_LoginCleanupDue( 1000, 1000 + RS_LOGIN_CLEANUP_INTERVAL ) == qtrue );
	// a clock that jumped back must not stop the cleanup for ever
	CHECK( RS_LoginCleanupDue( 1000, 900 ) == qtrue );
}


int main( void ) {
	test_alphabet_and_mapping();
	test_rejection_sampling();
	test_code_short();
	test_normalize();
	test_display();
	test_player_name();
	test_limiter();
	test_limiter_survives_reconnect();
	test_limiter_eviction();
	test_limiter_server_cap();
	test_cleanup_interval();

	if ( tests_failed != 0 ) {
		printf( "UNIT LOGIN FAILED: %d of %d checks failed\n", tests_failed, tests_run );
		return 1;
	}
	printf( "UNIT LOGIN PASSED (%d checks)\n", tests_run );
	return 0;
}
