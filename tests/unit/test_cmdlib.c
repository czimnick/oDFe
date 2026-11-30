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
// test_cmdlib.c -- unit test of the pure helpers of rs_cmdlib.c
//
// The engine functions these files reference are stubbed in stubs.c, so the
// test links and runs without a server.  It is built by
// tests/unit/run_unit.sh.

#include "../../code/recordsystem/rs_local.h"
#include "../../code/recordsystem/rs_cmdlib.h"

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


static void test_dftime_format( void ) {
	char buf[RS_CMDLIB_DFTIME_LEN];

	RS_MStimeToDFTime( 0, 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "0:000" );
	RS_MStimeToDFTime( 500, 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "0:500" );
	RS_MStimeToDFTime( 1500, 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "1:500" );
	// the three part format separates the milliseconds with a ':' as well
	RS_MStimeToDFTime( 61500, 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "1:01:500" );
	RS_MStimeToDFTime( 59999, 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "59:999" );
	RS_MStimeToDFTime( 60000, 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "1:00:000" );
	RS_MStimeToDFTime( 3661001, 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "61:01:001" );
	RS_MStimeToDFTime( 61500, 1, buf, sizeof( buf ) );
	CHECK_STR( buf, "-1:01:500" );
	RS_MStimeToDFTime( 61500, 2, buf, sizeof( buf ) );
	CHECK_STR( buf, "+1:01:500" );
	RS_MStimeToDFTime( 500, 1, buf, sizeof( buf ) );
	CHECK_STR( buf, "-0:500" );
}


static void test_dftime_parse( void ) {
	CHECK_INT( RS_DFTimeToMStime( "0:000" ), 0 );
	CHECK_INT( RS_DFTimeToMStime( "0:500" ), 500 );
	CHECK_INT( RS_DFTimeToMStime( "1:01.500" ), 61500 );
	CHECK_INT( RS_DFTimeToMStime( "1:01:500" ), 61500 );
	CHECK_INT( RS_DFTimeToMStime( "1:500" ), 1500 );
	CHECK_INT( RS_DFTimeToMStime( "59.999" ), 59999 );
	CHECK_INT( RS_DFTimeToMStime( "12" ), 12000 );
	// every character must be a digit, these are not times
	CHECK_INT( RS_DFTimeToMStime( "abc" ), 0 );
	CHECK_INT( RS_DFTimeToMStime( "12a:34" ), 0 );
	CHECK_INT( RS_DFTimeToMStime( "-5" ), 0 );
	CHECK_INT( RS_DFTimeToMStime( "1:2:3:4" ), 0 );
	CHECK_INT( RS_DFTimeToMStime( "" ), 0 );
	CHECK_INT( RS_DFTimeToMStime( NULL ), 0 );
	// shorter than any defrag run
	CHECK_INT( RS_DFTimeToMStime( "999999:00.000" ), 0 );
}


static void test_physic_mode_string( void ) {
	char buf[RS_CMDLIB_PHYSIC_LEN];

	RS_PhysicModeString( 0, -1, buf, sizeof( buf ) );
	CHECK_STR( buf, "vq3" );
	RS_PhysicModeString( 0, 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "vq3" );
	RS_PhysicModeString( 1, -1, buf, sizeof( buf ) );
	CHECK_STR( buf, "cpm" );
	RS_PhysicModeString( 0, 2, buf, sizeof( buf ) );
	CHECK_STR( buf, "vq3.2" );
	RS_PhysicModeString( 1, 7, buf, sizeof( buf ) );
	CHECK_STR( buf, "cpm.7" );
}


static void test_args( void ) {
	rs_cmdargs_t args;

	RS_InitCommonArgs( &args, 1, -1, RS_CMDLIB_PAGE );
	CHECK_INT( args.physic, 1 );
	CHECK_INT( args.mode, -1 );
	CHECK_INT( args.startat, 0 );
	CHECK( !args.show );
	CHECK_INT( args.count, 0 );

	{
		const char *argv[] = { "vq3", "show" };
		RS_ParseCommonArgs( argv, 2, &args );
		CHECK_INT( args.physic, 0 );
		CHECK_INT( args.mode, -1 );
		CHECK( args.show );
		CHECK_INT( args.count, 0 );
	}

	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	{
		const char *argv[] = { "cpm.3" };
		RS_ParseCommonArgs( argv, 1, &args );
		CHECK_INT( args.physic, 1 );
		CHECK_INT( args.mode, 3 );
	}

	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	{
		// "vq3.9" is no mode: the word is swallowed, the defaults stay
		const char *argv[] = { "vq3.9" };
		RS_ParseCommonArgs( argv, 1, &args );
		CHECK_INT( args.physic, 0 );
		CHECK_INT( args.mode, -1 );
		CHECK_INT( args.count, 0 );
	}

	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	{
		// mode.N keeps the physic of the current game
		const char *argv[] = { "cpm", "mode.4" };
		RS_ParseCommonArgs( argv, 2, &args );
		CHECK_INT( args.physic, 1 );
		CHECK_INT( args.mode, 4 );
	}

	RS_InitCommonArgs( &args, 0, -1, 5 );
	{
		const char *argv[] = { "more" };
		RS_ParseCommonArgs( argv, 1, &args );
		CHECK_INT( args.more, 1 );
		CHECK_INT( args.startat, 5 );
	}
	{
		const char *argv[] = { "more" };
		RS_ParseCommonArgs( argv, 1, &args );
		CHECK_INT( args.more, 2 );
		CHECK_INT( args.startat, 10 );
	}

	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	{
		// startat1 is page one, startat3000 is out of range
		const char *argv[] = { "startat1", "startat42", "startat3000", "startat99999999999" };
		RS_ParseCommonArgs( argv, 4, &args );
		CHECK_INT( args.startat, 41 );
	}

	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	{
		// positional arguments keep their order, keywords can be anywhere
		const char *argv[] = { "st1", "show", "cpm", "startat2" };
		RS_ParseCommonArgs( argv, 4, &args );
		CHECK_INT( args.count, 1 );
		CHECK_STR( args.arg[0], "st1" );
		CHECK_INT( args.startat, 1 );
		CHECK_INT( args.physic, 1 );
		CHECK( args.show );
	}

	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	{
		// a bare "mode" is no ruleset word ("!popular mode" is the kind), a
		// valid mode1/mode.1 still selects the game mode
		const char *argv[] = { "mode", "mode1", "mode.2" };
		RS_ParseCommonArgs( argv, 3, &args );
		CHECK_INT( args.count, 1 );
		CHECK_STR( args.arg[0], "mode" );
		CHECK_INT( args.mode, 2 );
		CHECK( args.ruleset );
	}

	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	{
		// more positional arguments than the parser keeps are ignored
		const char *argv[] = { "a", "b", "c", "d", "e", "f", "g", "h", "i", "j" };
		RS_ParseCommonArgs( argv, 10, &args );
		CHECK_INT( args.count, RS_CMDLIB_ARGS );
		CHECK_STR( args.arg[RS_CMDLIB_ARGS - 1], "h" );
	}

	RS_InitCommonArgs( &args, 0, -1, RS_CMDLIB_PAGE );
	{
		// an argument longer than the buffer is cut, not overflowed
		char long_arg[200];
		const char *argv[1];

		memset( long_arg, 'x', sizeof( long_arg ) - 1 );
		long_arg[sizeof( long_arg ) - 1] = '\0';
		argv[0] = long_arg;
		RS_ParseCommonArgs( argv, 1, &args );
		CHECK_INT( args.count, 1 );
		CHECK_INT( (int)strlen( args.arg[0] ), RS_CMDLIB_ARG_LEN - 1 );
	}
}


static void test_paging( void ) {
	CHECK_INT( RS_PagingClamp( 0, 0 ), 0 );
	CHECK_INT( RS_PagingClamp( 0, 10 ), 0 );
	CHECK_INT( RS_PagingClamp( 10, 0 ), 0 );
	CHECK_INT( RS_PagingClamp( 10, 3 ), 10 );
	CHECK_INT( RS_PagingClamp( 1, 0 ), 0 );

	// !find "page##": page 1 (like no page) keeps the offset, a number
	// behind RS_CMDLIB_MAX_PAGE is ignored and a long argument is read, not
	// copied into a char[5]
	CHECK_INT( RS_PageStartat( "page", 12, 0 ), 0 );
	CHECK_INT( RS_PageStartat( "page1", 12, 7 ), 7 );
	CHECK_INT( RS_PageStartat( "page2", 12, 0 ), 12 );
	CHECK_INT( RS_PageStartat( "page3", 12, 0 ), 24 );
	CHECK_INT( RS_PageStartat( "page0", 12, 5 ), 5 );
	CHECK_INT( RS_PageStartat( "page3000", 12, 5 ), 5 );
	CHECK_INT( RS_PageStartat( "page2999", 12, 0 ), 12 * 2998 );
	CHECK_INT( RS_PageStartat( "page1234567890", 12, 5 ), 5 );
	CHECK_INT( RS_PageStartat( "st1", 12, 5 ), 5 );
}


/*
===============
test_rate_value

A "!ratemap rate|skill <n>" vote needs a rating of 1..5: the module writes
"rate<n>=rate<n>+1", so 0 and everything above 5 is a usage error.
===============
*/
static void test_rate_value( void ) {
	CHECK( !RS_RateValueValid( -1 ) );
	CHECK( !RS_RateValueValid( 0 ) );
	CHECK( RS_RateValueValid( 1 ) );
	CHECK( RS_RateValueValid( 3 ) );
	CHECK( RS_RateValueValid( 5 ) );
	CHECK( !RS_RateValueValid( 6 ) );
	CHECK( !RS_RateValueValid( 10 ) );
}


static void test_text( void ) {
	char buf[16];

	CHECK_STR( RS_NullStr( NULL ), "" );
	CHECK_STR( RS_NullStr( "x" ), "x" );

	RS_ChatEscape( "he said \"hi\"", buf, sizeof( buf ) );
	CHECK_STR( buf, "he said 'hi'" );
	RS_ChatEscape( "one\ntwo\tthree", buf, sizeof( buf ) );
	CHECK_STR( buf, "onetwothree" );
	RS_ChatEscape( "^1colour^7", buf, sizeof( buf ) );
	CHECK_STR( buf, "^1colour^7" );
	RS_ChatEscape( "0123456789abcdef", buf, sizeof( buf ) );
	CHECK_STR( buf, "0123456789abcde" );
	RS_ChatEscape( NULL, buf, sizeof( buf ) );
	CHECK_STR( buf, "" );
}


static void test_like_escape( void ) {
	char buf[32];

	CHECK_INT( RS_LikeEscape( "alpha", buf, sizeof( buf ) ), 5 );
	CHECK_STR( buf, "alpha" );
	CHECK_INT( RS_LikeEscape( "100%", buf, sizeof( buf ) ), 5 );
	CHECK_STR( buf, "100!%" );
	CHECK_INT( RS_LikeEscape( "under_score", buf, sizeof( buf ) ), 12 );
	CHECK_STR( buf, "under!_score" );
	CHECK_INT( RS_LikeEscape( "a!b", buf, sizeof( buf ) ), 4 );
	CHECK_STR( buf, "a!!b" );
	CHECK_INT( RS_LikeEscape( "abcdef", buf, 5 ), -1 );
}


/*
===============
test_map_name

The map word of a chat command is lower cased and stripped of the characters
that could end the quoted query text or the print command of the reply; the
characters of real map names (_, -, ., +, #, []) stay.
===============
*/
static void test_map_name( void ) {
	char buf[RS_CMDLIB_MAPNAME];

	CHECK_INT( RS_MapNameClean( "St1", buf, sizeof( buf ) ), 3 );
	CHECK_STR( buf, "st1" );
	CHECK_INT( RS_MapNameClean( "17+CTF", buf, sizeof( buf ) ), 6 );
	CHECK_STR( buf, "17+ctf" );
	CHECK_INT( RS_MapNameClean( "0ups_beta2a", buf, sizeof( buf ) ), 11 );
	CHECK_STR( buf, "0ups_beta2a" );
	CHECK_INT( RS_MapNameClean( "adm10-hard-f", buf, sizeof( buf ) ), 12 );
	CHECK_STR( buf, "adm10-hard-f" );
	CHECK_INT( RS_MapNameClean( "[1338]", buf, sizeof( buf ) ), 6 );
	CHECK_STR( buf, "[1338]" );
	CHECK_INT( RS_MapNameClean( "a1.b2", buf, sizeof( buf ) ), 5 );
	CHECK_STR( buf, "a1.b2" );

	// a quote, a backslash and a percent would break the quoted text or the
	// format, a newline would end the server command
	CHECK_INT( RS_MapNameClean( "st1'; DROP TABLE mapdata.xyz; --", buf, sizeof( buf ) ), 31 );
	CHECK_STR( buf, "st1; drop table mapdata.xyz; --" );
	CHECK_INT( RS_MapNameClean( "a\\b%c'd\"e", buf, sizeof( buf ) ), 5 );
	CHECK_STR( buf, "abcde" );
	CHECK_INT( RS_MapNameClean( "one\ntwo", buf, sizeof( buf ) ), 6 );
	CHECK_STR( buf, "onetwo" );

	// a name longer than the buffer is cut, not overflowed
	{
		char long_name[200];

		memset( long_name, 'A', sizeof( long_name ) - 1 );
		long_name[sizeof( long_name ) - 1] = '\0';
		CHECK_INT( RS_MapNameClean( long_name, buf, sizeof( buf ) ), RS_CMDLIB_MAPNAME - 1 );
	}
	CHECK_INT( RS_MapNameClean( "", buf, sizeof( buf ) ), 0 );
	CHECK_STR( buf, "" );
	CHECK_INT( RS_MapNameClean( NULL, buf, sizeof( buf ) ), 0 );
	CHECK_STR( buf, "" );
}


/*
===============
test_features

The weapons/items/funcs tables of the map catalogue: the map feature
bits, the words !find accepts and the labels !mapinfo prints (the Team
Arena weapons are "TA:chain" in mapinfo and "chain" in find).
===============
*/
static void test_features( void ) {
	char	buf[256];
	int		count;
	int		bit;

	CHECK_INT( RS_FeatureTable( RS_FEATURE_WEAPONS, &count ) != NULL ? count : -1, 13 );
	CHECK_INT( RS_FeatureTable( RS_FEATURE_ITEMS, &count ) != NULL ? count : -1, 21 );
	CHECK_INT( RS_FeatureTable( RS_FEATURE_FUNCS, &count ) != NULL ? count : -1, 13 );
	CHECK_STR( RS_FeatureColumn( RS_FEATURE_WEAPONS ), "weapons" );
	CHECK_STR( RS_FeatureColumn( RS_FEATURE_ITEMS ), "items" );
	CHECK_STR( RS_FeatureColumn( RS_FEATURE_FUNCS ), "funcs" );

	// the fixture row of st1: weapons 0, items 0, funcs 98336 (movingobject)
	CHECK_INT( RS_FeatureNames( RS_FEATURE_WEAPONS, 0, buf, sizeof( buf ) ), 0 );
	CHECK_STR( buf, "" );
	CHECK_INT( RS_FeatureNames( RS_FEATURE_FUNCS, 98336, buf, sizeof( buf ) ), 13 );
	CHECK_STR( buf, "movingobject " );
	// 0x1000 of the weapons is the Team Arena chain lightning, 0x1000 of the
	// items is the quad
	CHECK_INT( RS_FeatureNames( RS_FEATURE_WEAPONS, 0x1000, buf, sizeof( buf ) ), 9 );
	CHECK_STR( buf, "TA:chain " );
	CHECK_INT( RS_FeatureNames( RS_FEATURE_ITEMS, 0x1000, buf, sizeof( buf ) ), 5 );
	CHECK_STR( buf, "quad " );
	// weapons 64 (0x40) of the adm maps
	CHECK_INT( RS_FeatureNames( RS_FEATURE_WEAPONS, 64, buf, sizeof( buf ) ), 3 );
	CHECK_STR( buf, "rl " );
	// the bits of the highest entries, in table order
	CHECK_INT( RS_FeatureNames( RS_FEATURE_ITEMS, 0x200000 | 0x100000, buf, sizeof( buf ) ), 10 );
	CHECK_STR( buf, "kami invu " );
	CHECK_INT( RS_FeatureNames( RS_FEATURE_FUNCS, 0x2000 | 0x2, buf, sizeof( buf ) ), 10 );
	CHECK_STR( buf, "door lava " );
	// a buffer that cannot hold the list is reported, not overflowed
	CHECK_INT( RS_FeatureNames( RS_FEATURE_FUNCS, 0x2000 | 0x2, buf, 4 ), -1 );

	// the "!find help" legend uses the find words
	CHECK( RS_FeatureWords( RS_FEATURE_WEAPONS, buf, sizeof( buf ) ) > 0 );
	CHECK_STR( buf, "gaunt mg sg gl rl lg rg pg bfg hook chain nail proxlaunch " );
	CHECK( RS_FeatureWords( RS_FEATURE_FUNCS, buf, sizeof( buf ) ) > 0 );
	CHECK_STR( buf, "door button teleporter jumppad movingobject shootergrenade "
		"shooterplasma shooterrocket slick water fog slime lava " );

	CHECK( RS_FeatureBit( RS_FEATURE_WEAPONS, "rl", &bit ) );
	CHECK_INT( bit, 64 );
	CHECK( RS_FeatureBit( RS_FEATURE_ITEMS, "haste", &bit ) );
	CHECK_INT( bit, 0x40 );
	CHECK( RS_FeatureBit( RS_FEATURE_FUNCS, "lava", &bit ) );
	CHECK_INT( bit, 0x2000 );
	CHECK( !RS_FeatureBit( RS_FEATURE_ITEMS, "rl", &bit ) );
	CHECK( !RS_FeatureBit( RS_FEATURE_WEAPONS, "nosuchfeature", &bit ) );
	// !find does not care about the case of a feature word
	CHECK( RS_FeatureBit( RS_FEATURE_WEAPONS, "RL", &bit ) );

	CHECK( RS_FeatureLookup( "rl", NULL, &bit ) );
	CHECK_INT( bit, 64 );
	CHECK( RS_FeatureLookup( "chain", NULL, &bit ) );
	CHECK_INT( bit, 0x1000 );
	CHECK( RS_FeatureLookup( "quad", NULL, &bit ) );
	CHECK_INT( bit, 0x1000 );
	CHECK( !RS_FeatureLookup( "nosuchfeature", NULL, &bit ) );
	CHECK( !RS_FeatureLookup( "", NULL, &bit ) );
}


/*
===============
test_diff_string

The "[+diff]" of the one line record replies: the distance to the record of the
ruleset, absolute, in the df time format with the '+'/'-' prefix.
===============
*/
static void test_diff_string( void ) {
	char buf[RS_CMDLIB_DFTIME_LEN];

	RS_DiffString( 61548, 60000, 2, buf, sizeof( buf ) );
	CHECK_STR( buf, "+1:548" );
	// the arguments are a time and a record, not an earlier and a later value
	RS_DiffString( 60000, 61548, 2, buf, sizeof( buf ) );
	CHECK_STR( buf, "+1:548" );
	RS_DiffString( 60000, 60000, 2, buf, sizeof( buf ) );
	CHECK_STR( buf, "+0:000" );
	// a time in front of the record is shown as time gained
	RS_DiffString( 30000, 60000, 1, buf, sizeof( buf ) );
	CHECK_STR( buf, "-30:000" );
	RS_DiffString( 60411, 60000, 1, buf, sizeof( buf ) );
	CHECK_STR( buf, "-0:411" );
}


/*
===============
test_top_row

The two row formats of "!top" (modules/top/top.c): the record holder has no
distance, every other row has the red distance and the date/country column.
===============
*/
static void test_top_row( void ) {
	char buf[512];

	CHECK( RS_TopRowText( buf, sizeof( buf ), 1, "", 26, "^1alpha^7", "^3",
		"1:00:000", "+0:000", "", qtrue ) >= 0 );
	CHECK_STR( buf, "print \"^3   1. ^7^1alpha^7                 ^3^3  1:00:000 ^3                                 ^7\n\"" );

	CHECK( RS_TopRowText( buf, sizeof( buf ), 2, "", 17, "alphabet", "^3",
		"1:00:137", "+0:137", "", qfalse ) >= 0 );
	CHECK_STR( buf, "print \"^3   2. ^7alphabet         ^3^3  1:00:137^7  ^1    +0:137 ^3                    ^7\n\"" );

	// the detail row: upper cased country, old record colour, the date column
	CHECK( RS_TopRowText( buf, sizeof( buf ), 2, "DE  ", 26, "^1alpha^7", "^7",
		"1:00:000", "+0:000", "2023-11-14 22:13", qfalse ) >= 0 );
	CHECK_STR( buf, "print \"^3   2. ^7DE  ^1alpha^7                 ^3^7  1:00:000^7  ^1    +0:000 ^3    2023-11-14 22:13^7\n\"" );

	// a buffer that cannot hold the row is reported, not overflowed
	CHECK_INT( RS_TopRowText( buf, 16, 1, "", 22, "name", "^3", "0:000", "+0:000", "", qtrue ), -1 );
}


/*
===============
test_popular_helpers

The bar length of "!popular" (ten steps, no divide by zero) and its time range
words (the number is read into a bounded buffer).
===============
*/
static void test_popular_helpers( void ) {
	int days;

	CHECK_INT( RS_PopularBarLen( 10, 10 ), 10 );
	CHECK_INT( RS_PopularBarLen( 5, 10 ), 5 );
	CHECK_INT( RS_PopularBarLen( 1, 10 ), 1 );
	CHECK_INT( RS_PopularBarLen( 1, 3 ), 3 );
	CHECK_INT( RS_PopularBarLen( 0, 10 ), 0 );
	// a zero maxCount must be checked before dividing by it
	CHECK_INT( RS_PopularBarLen( 5, 0 ), 0 );
	CHECK_INT( RS_PopularBarLen( 20, 10 ), 10 );

	// time range words
	CHECK( RS_PopularDays( "lastday", &days ) );
	CHECK_INT( days, 1 );
	CHECK( RS_PopularDays( "lastweek", &days ) );
	CHECK_INT( days, 7 );
	CHECK( RS_PopularDays( "lastmonth", &days ) );
	CHECK_INT( days, 30 );
	CHECK( RS_PopularDays( "lastyear", &days ) );
	CHECK_INT( days, 365 );
	CHECK( RS_PopularDays( "last", &days ) );
	CHECK_INT( days, 7 );
	CHECK( RS_PopularDays( "last14", &days ) );
	CHECK_INT( days, 14 );
	CHECK( RS_PopularDays( "last0", &days ) );
	CHECK_INT( days, 0 );
	// a day count is capped, "last99999" becomes all time
	CHECK( RS_PopularDays( "last99999", &days ) );
	CHECK_INT( days, RS_CMDLIB_MAX_DAYS );
	CHECK( RS_PopularDays( "alltime", &days ) );
	CHECK_INT( days, 0 );
	CHECK( RS_PopularDays( "all", &days ) );
	CHECK_INT( days, 0 );
	// no time range
	CHECK( !RS_PopularDays( "lastfoo", &days ) );
	CHECK( !RS_PopularDays( "lastx10", &days ) );
	CHECK( !RS_PopularDays( "maple", &days ) );
	CHECK( !RS_PopularDays( NULL, &days ) );
}


/*
===============
test_date_string

The "!top detail" date is formatted from a time_t; the helper takes a
timestamp and formats the UTC date with the reentrant form.
===============
*/
static void test_date_string( void ) {
	char buf[32];

	RS_DateString( 1700000001, buf, sizeof( buf ) );
	CHECK_STR( buf, "2023-11-14 22:13" );
	RS_DateString( 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "" );
	RS_DateString( -5, buf, sizeof( buf ) );
	CHECK_STR( buf, "" );
}


/*
===============
test_date_string_cet

The record lists format
gmtime( timestamp + 7200 ) as "%Y-%m-%d %H:%M cet"; the zone is the literal
text, not the timezone of the host.
===============
*/
static void test_date_string_cet( void ) {
	char buf[32];

	RS_DateStringCet( 1700000001, buf, sizeof( buf ) );
	CHECK_STR( buf, "2023-11-15 00:13 cet" );
	// the year of a timestamp that moves into the next year with the +2 hours
	RS_DateStringCet( 1704067200, buf, sizeof( buf ) );
	CHECK_STR( buf, "2024-01-01 02:00 cet" );
	RS_DateStringCet( 0, buf, sizeof( buf ) );
	CHECK_STR( buf, "" );
	RS_DateStringCet( -5, buf, sizeof( buf ) );
	CHECK_STR( buf, "" );
}


/*
===============
test_rank_tie_names

The name list of "!rank" (the entries of "!rank").  One server
command per line, a line every eight names, and the last name of the group
without the separator that is stripped from the buffer.
===============
*/
static void test_rank_tie_names( void ) {
	rs_reply_t	reply;
	const char	*names[9];
	int			i;

	for ( i = 0; i < 9; i++ ) {
		names[i] = "player";
	}

	// the reply buffer holds the recipient marker first, then the command line
	RS_ReplyInit( &reply, qfalse );
	CHECK( !reply.toAll );
	RS_ReplyRankTieNames( &reply, names, 1, 0, qtrue );
	CHECK_STR( reply.line + 1, "print \"\n^7player\"" );

	// two names: "^7a^2,^7 b" (no '^' may be left behind)
	names[0] = "alpha";
	names[1] = "beta";
	RS_ReplyInit( &reply, qfalse );
	RS_ReplyRankTieNames( &reply, names, 2, 0, qtrue );
	CHECK_STR( reply.line + 1, "print \"\n^7alpha^2,^7 beta\"" );

	// three names, the last one keeps the green of the separator
	names[2] = "gamma";
	RS_ReplyInit( &reply, qfalse );
	RS_ReplyRankTieNames( &reply, names, 3, 0, qtrue );
	CHECK_STR( reply.line + 1, "print \"\n^7alpha^2,^7 beta^2,^7gamma^2\"" );

	// a full line of eight: the separator of the eighth name stays, the rest of
	// the group is a second line
	for ( i = 0; i < 8; i++ ) {
		names[i] = "p";
	}
	RS_ReplyInit( &reply, qfalse );
	RS_ReplyRankTieNames( &reply, names, 8, 0, qfalse );
	CHECK_STR( reply.line + 1, "print \"\n^7p^2,^7 p^2,^7p^2, ^7p^2, ^7p^2, ^7p^2, ^7p^2, ^7p^2, \"" );

	// the ninth name starts the last line at position 8
	names[8] = "last";
	RS_ReplyInit( &reply, qfalse );
	RS_ReplyRankTieNames( &reply, names + 8, 1, 8, qtrue );
	CHECK_STR( reply.line + 1, "print \"\n^7last^2\"" );

	// the name of a record without a player name is empty, like RS_NullStr
	names[0] = "";
	names[1] = "gamma";
	RS_ReplyInit( &reply, qfalse );
	RS_ReplyRankTieNames( &reply, names, 2, 2, qtrue );
	CHECK_STR( reply.line + 1, "print \"\n^7^2, ^7gamma^2\"" );
}


// the guard in front of the heavy commands: one job per class, and a run that
// took RS_CMDLIB_HEAVY_SLOW ms or more keeps its class closed for
// RS_CMDLIB_HEAVY_COOLDOWN ms
static void test_heavy_guard( void ) {
	rs_clock_ms = 1000;
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_POPULAR ) == qtrue );
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_POPULAR ) == qfalse );
	// another class is independent
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_FIND ) == qtrue );
	RS_HeavyCommandFinished( RS_HEAVY_FIND );

	// the run took two seconds, so the class cools down after the completion
	rs_clock_ms = 3000;
	RS_HeavyCommandFinished( RS_HEAVY_POPULAR );
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_POPULAR ) == qfalse );
	rs_clock_ms = 3000 + RS_CMDLIB_HEAVY_COOLDOWN - 1;
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_POPULAR ) == qfalse );
	rs_clock_ms = 3000 + RS_CMDLIB_HEAVY_COOLDOWN;
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_POPULAR ) == qtrue );

	// a fast run does not block its class
	rs_clock_ms += 100;
	RS_HeavyCommandFinished( RS_HEAVY_POPULAR );
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_POPULAR ) == qtrue );
	RS_HeavyCommandFinished( RS_HEAVY_POPULAR );

	// a completion that never comes (session reset) is ignored after the stale
	// interval instead of blocking the class for ever
	rs_clock_ms = 500000;
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_RANKINGS ) == qtrue );
	rs_clock_ms += RS_CMDLIB_HEAVY_STALE;
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_RANKINGS ) == qtrue );
	RS_HeavyCommandFinished( RS_HEAVY_RANKINGS );

	// no class and an out of range class are never refused
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_NONE ) == qtrue );
	CHECK( RS_HeavyCommandAllow( RS_HEAVY_COUNT ) == qtrue );
}


int main( void ) {
	test_dftime_format();
	test_dftime_parse();
	test_physic_mode_string();
	test_args();
	test_paging();
	test_rate_value();
	test_map_name();
	test_features();
	test_text();
	test_like_escape();
	test_diff_string();
	test_top_row();
	test_popular_helpers();
	test_date_string();
	test_date_string_cet();
	test_rank_tie_names();
	test_heavy_guard();

	if ( tests_failed != 0 ) {
		printf( "UNIT FAILED: %d of %d checks failed\n", tests_failed, tests_run );
		return 1;
	}
	printf( "UNIT PASSED (%d checks)\n", tests_run );
	return 0;
}
