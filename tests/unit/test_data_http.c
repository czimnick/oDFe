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
// test_data_http.c -- unit test of the HTTP backend of rs_data.h (rs_data_http.c)
//
// Every function of rs_data.h has a canned answer here, shaped after the schemas
// of docs/ingame-api/openapi.yaml (the spec carries no recorded
// examples, so the answers are written from the schemas), and the request the
// function builds is compared with the schema.  Then every answer is attacked:
// truncated at every position, one byte flipped, every field replaced by a wrong
// type or a hostile number, arrays above the bound, invalid UTF-8, embedded NUL,
// deep nesting.  The result has to be success or RS_ERR_INTERNAL, never a crash
// (run with RS_UNIT_SANITIZE=1 for AddressSanitizer and UBSan).
// The transport is a function pointer: no curl, no network, no server.
// It is built by tests/unit/run_unit.sh.

#include "../../code/recordsystem/rs_local.h"
#include "../../code/recordsystem/rs_data_backend.h"
#include "../../code/recordsystem/rs_http.h"
#include "../../code/libcjson/cJSON.h"

#include "stubs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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


/* ---- the mock transport --------------------------------------------------------- */

static char			mock_body[70000];		// the answer of the next data call
static int			mock_status = 200;
static int			mock_retry_after;
static qboolean		mock_fail;				// no answer at all
static char			mock_last_url[300];
static char			mock_last_method[8];
static char			mock_last_body[16384];
static int			mock_data_calls;

static const char APPROVED[] =
	"{\"status\":\"approved\",\"server_id\":7,\"server_uuid\":\"56475aa7-5463-474c-0285-df5dbf2bcab7\","
	"\"fingerprint\":\"56475aa7\",\"token\":\"q3i1_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\","
	"\"token_expires_in\":600,\"heartbeat_min\":30,\"heartbeat_max\":60,\"server_time\":1795900000}";

static qboolean MockTransport( const rs_http_request_t *req, rs_http_response_t *resp ) {
	const char *answer;

	if ( strstr( req->url, "/register-server" ) != NULL ) {
		resp->status = 200;
		resp->body = strdup( APPROVED );
		resp->bodyLen = (int)strlen( APPROVED );
		return qtrue;
	}
	mock_data_calls++;
	Q_strncpyz( mock_last_url, req->url, sizeof( mock_last_url ) );
	Q_strncpyz( mock_last_method, req->method, sizeof( mock_last_method ) );
	mock_last_body[0] = '\0';
	if ( req->body != NULL ) {
		Q_strncpyz( mock_last_body, req->body, sizeof( mock_last_body ) );
	}
	if ( mock_fail ) {
		Q_strncpyz( resp->error, "timed out", sizeof( resp->error ) );
		return qfalse;
	}
	answer = mock_body;
	resp->status = mock_status;
	resp->retryAfter = mock_retry_after;
	resp->body = strdup( answer );
	resp->bodyLen = (int)strlen( answer );
	return qtrue;
}

static long long MockClock( void ) {
	return 1795900000;
}

static qboolean MockRandom( unsigned char *buf, int len ) {
	memset( buf, 0x5a, len );
	return qtrue;
}

static char key_path[300];

static void StartSession( void ) {
	rs_http_config_t	cfg;
	rs_http_snapshot_t	snap;

	RS_HttpShutdown();
	unlink( key_path );
	memset( &cfg, 0, sizeof( cfg ) );
	Q_strncpyz( cfg.url, "https://q3df.org/api/ingame", sizeof( cfg.url ) );
	Q_strncpyz( cfg.keyFile, key_path, sizeof( cfg.keyFile ) );
	RS_HttpSetClock( MockClock );
	RS_HttpSetRandom( MockRandom );
	if ( !RS_HttpInit( &cfg, MockTransport ) ) {
		printf( "cannot start the session\n" );
		exit( 1 );
	}
	memset( &snap, 0, sizeof( snap ) );
	Q_strncpyz( snap.name, "t", sizeof( snap.name ) );
	Q_strncpyz( snap.map, "st1", sizeof( snap.map ) );
	snap.port = 27960;
	RS_HttpSetSnapshot( &snap );
}

// the next data answer
static void Answer( int status, const char *body ) {
	mock_status = status;
	mock_fail = qfalse;
	mock_retry_after = 0;
	Q_strncpyz( mock_body, body, sizeof( mock_body ) );
}


/* ---- the fixtures: one canned answer per function ------------------------------- */

#define FX_LOGIN_START	"{\"id\":12,\"code\":\"AB23CD45\",\"expires_in\":600}"
#define FX_OK			"{\"ok\":true}"
#define FX_LOGIN_POLL	"{\"rows\":[{\"id\":5,\"kind\":\"applied\",\"userid\":42,\"visname\":\"^2Caf\\u00e9\"},{\"id\":6,\"kind\":\"denied\"},{\"id\":7,\"kind\":\"expired\"},{\"id\":8,\"kind\":\"failed\"}]}"
#define FX_USER_FIND	"{\"matches\":[{\"id\":3,\"visname\":\"^1Alpha\",\"strip_visname\":\"Alpha\"},{\"id\":9,\"visname\":\"Alp\",\"strip_visname\":\"Alp\"}]}"
#define FX_USER_INFO	"{\"found\":true,\"visname\":\"^3Bob\",\"country\":\"DE\",\"total\":17}"
#define FX_USER_STATS	"{\"stats\":[{\"physic\":1,\"mode\":-1,\"count\":10,\"records\":2,\"top3\":4,\"top5\":6,\"averank\":7.25},{\"physic\":0,\"mode\":3,\"count\":1,\"records\":0,\"top3\":0,\"top5\":1,\"averank\":4}]}"
#define FX_USER_MAPLIST	"{\"rows\":[{\"map\":\"st1\",\"mstime\":12345,\"ts\":1700000000,\"dfrank\":3,\"dfcnt\":40,\"extra\":-5},{\"map\":\"pro-q3tourney4\",\"mstime\":999,\"ts\":1700000001,\"dfrank\":1,\"dfcnt\":2,\"extra\":0}]}"
#define FX_USER_BEATEN	"{\"rows\":[{\"map\":\"st1\",\"mstime\":12000,\"ts\":1700000000,\"visname\":\"^4Zed\",\"strip_visname\":\"Zed\",\"dfrank\":2,\"dfcnt\":40}]}"
#define FX_USER_HISTORY	"{\"count_now\":41,\"rows\":[{\"mstime\":12345,\"ts\":1700000000,\"dfrank\":3,\"dfcnt\":40,\"dfranknow\":4},{\"mstime\":13000,\"ts\":1690000000,\"dfrank\":5,\"dfcnt\":30,\"dfranknow\":9}]}"
#define FX_USER_ALIASES	"{\"rows\":[{\"nickname\":\"^1Old\",\"count\":9},{\"nickname\":\"New\",\"count\":2}]}"
#define FX_ADMIN_BITS	"{\"bits\":4294967295}"
#define FX_RANKPOS		"{\"found\":true,\"mstime\":12345,\"dfrank\":3,\"count\":40,\"record\":9999,\"timestamp\":1700000000}"
#define FX_RANK_STATS	"{\"count\":40,\"record\":9999}"
#define FX_RANK_OFTIME	"{\"rank\":4}"
#define FX_RANK_TIES	"{\"visnames\":[\"^1A\",\"B\",\"C\"]}"
#define FX_ROW			"{\"mstime\":9999,\"dfrank\":1,\"userid\":3,\"timestamp\":1700000000,\"defrag_version\":19108,\"visname\":\"^1Alpha\",\"strip_visname\":\"Alpha\",\"country\":\"DE\"}"
#define FX_TOP			"{\"rows\":[" FX_ROW "," FX_ROW "]}"
#define FX_TOP_COMBINED	"{\"record\":20000,\"rows\":[{\"visname\":\"^1A\",\"strip_visname\":\"A\",\"country\":\"AT\",\"total\":20000,\"timestamp\":1700000000,\"dfrank\":1}]}"
#define FX_COUNTRY_CUP	"{\"entries\":[{\"code\":\"DE\",\"ranks\":[1,3,8]},{\"code\":\"PL\",\"ranks\":[2,4,5]}]}"
#define FX_FEED			"{\"rows\":[{\"timestamp\":1700000000,\"mstime\":9999,\"physic\":1,\"mode\":-1,\"dfrank\":1,\"count\":40,\"map\":\"st1\",\"visname\":\"^1A\",\"strip_visname\":\"A\"}]}"
#define FX_POPULAR		"{\"rows\":[{\"name\":\"st1\",\"detail\":\"\",\"count\":50,\"physic\":0,\"mode\":0},{\"name\":\"\",\"detail\":\"\",\"count\":20,\"physic\":1,\"mode\":-1}]}"
#define FX_COMPARE		"{\"rows\":[{\"map\":\"st1\",\"mstime1\":9000,\"mstime2\":9500}]}"
#define FX_RECENT_MAPS	"{\"rows\":[{\"name\":\"st1\",\"longname\":\"Strafe Test 1\",\"author\":\"Me\"}]}"
#define FX_MAP_FIND		"{\"total\":30,\"rows\":[{\"map\":\"st1\",\"records\":40},{\"map\":\"st2\",\"records\":7}]}"
#define FX_MAP_INFO		"{\"found\":true,\"name\":\"st1\",\"longname\":\"Strafe Test 1\",\"author\":\"Me\",\"weapons\":2,\"items\":4,\"funcs\":8,\"created\":\"2020-01-02 03:04:05\"}"
#define FX_MAP_RATES	"{\"found\":true,\"ratecount\":\"12\",\"rateavg\":\"4.25\",\"skillcount\":\"3\",\"skillavg\":\"2.5\"}"
#define FX_MAP_RATE		"{\"outcome\":\"voted\",\"rates\":" FX_MAP_RATES "}"
#define FX_MAP_RANDOM	"{\"rows\":[{\"map\":\"st1\",\"records\":40}]}"
#define FX_SERVERS		"{\"servers\":[{\"server_id\":3,\"name\":\"^1Srv\",\"map\":\"st1\",\"address\":\"1.2.3.4:27961\",\"players\":5}]}"
#define FX_SERVER_STATUS "{\"found\":true,\"name\":\"^1Srv\",\"map\":\"st1\",\"address\":\"1.2.3.4\",\"cur_players\":2,\"speedaward\":1200,\"speedaward_name\":\"Fast\",\"players\":[{\"name\":\"^1P\",\"logged_in\":true,\"spectator\":false,\"mstime\":8000},{\"name\":\"S\",\"logged_in\":false,\"spectator\":true,\"mstime\":0}]}"
#define FX_WHO			"{\"rows\":[{\"server_id\":3,\"userid\":42,\"visname\":\"^1Alpha\",\"name_colors\":\"^1Alp^7ha\",\"strip_visname\":\"Alpha\"}]}"
#define FX_SUBMIT		"{\"result\":\"improved\",\"rank\":2,\"count\":40,\"announcements\":[\"^1Alpha^7 you are now rank 2 of 40 with 0:09.999 [-0.100]\"],\"replayed\":false}"
#define FX_PING			"{\"api\":1,\"backend\":\"q3df.org ingame api 1\",\"time\":1795900000}"


/* ---- one runner per function: the call and its outcome ---------------------------- */

typedef struct fixture_s {
	const char	*name;
	const char	*body;
	int			( *run )( void );	// the error code of the call, RS_ERR_NONE = success
	const char	*url;				// the endpoint below the base
} fixture_t;

static rs_err_t			run_err;
static rs_serverlist_t	run_servers;
static rs_serverstatus_t run_status;

static int Rc( qboolean ok ) {
	if ( ok ) {
		return RS_ERR_NONE;
	}
	return run_err.code == RS_ERR_NONE ? -1 : (int)run_err.code;
}

static int Run_LoginStart( void ) { rs_login_start_req_t req; rs_login_start_res_t res; memset( &req, 0, sizeof( req ) ); Q_strncpyz( req.name, "Bob", sizeof( req.name ) ); Q_strncpyz( req.ip, "1.2.3.4", sizeof( req.ip ) ); req.client_num = 3; return Rc( RS_HttpDataLoginStart( &req, &res, &run_err ) ); }
static int Run_LoginCancel( void ) { return Rc( RS_HttpDataLoginCancel( 7, 12, &run_err ) ); }
static int Run_LoginPoll( void ) { int ids[4] = { 5, 6, 7, 8 }; rs_login_poll_row_t rows[RS_LOGIN_POLL_MAX]; int n; return Rc( RS_HttpDataLoginPoll( 7, ids, 4, rows, &n, RS_LOGIN_POLL_MAX, &run_err ) ); }
static int Run_Touch( void ) { return Rc( RS_HttpDataUserTouchLogin( 7, 42, &run_err ) ); }
static int Run_Logout( void ) { return Rc( RS_HttpDataUserLogout( 42, &run_err ) ); }
static int Run_UserFind( void ) { rs_userlookup_s out; return Rc( RS_HttpDataUserFind( "alp", qfalse, &out, &run_err ) ); }
static int Run_UserInfo( void ) { rs_userinfo_t out; return Rc( RS_HttpDataUserInfo( 42, &out, &run_err ) ); }
static int Run_UserStats( void ) { rs_userstat_t stats[RS_DATA_USER_STATS_MAX]; int n; return Rc( RS_HttpDataUserStats( 42, stats, &n, RS_DATA_USER_STATS_MAX, &run_err ) ); }
static int Run_MapList( void ) { rs_usermaprow_t rows[RS_DATA_PAGE_MAX]; int n; return Rc( RS_HttpDataUserMapList( 42, 1, -1, RS_USER_LIST_BEST, 0, rows, &n, RS_DATA_PAGE_MAX, &run_err ) ); }
static int Run_Beaten( void ) { rs_userbeatenrow_t rows[RS_DATA_PAGE_MAX]; int n; return Rc( RS_HttpDataUserBeaten( 42, 1, -1, qtrue, 0, rows, &n, RS_DATA_PAGE_MAX, &run_err ) ); }
static int Run_History( void ) { rs_userhistory_t out; return Rc( RS_HttpDataUserHistory( 42, "st1", 1, -1, 0, RS_DATA_PAGE_MAX, &out, &run_err ) ); }
static int Run_Aliases( void ) { rs_useralias_t rows[RS_DATA_PAGE_MAX]; int n; return Rc( RS_HttpDataUserAliases( 42, 0, rows, &n, RS_DATA_PAGE_MAX, &run_err ) ); }
static int Run_AdminBits( void ) { unsigned int bits; return Rc( RS_HttpDataAdminBits( 42, 7, &bits, &run_err ) ); }
static int Run_AdminLog( void ) { return Rc( RS_HttpDataAdminLog( 42, 7, 3, "map st1", &run_err ) ); }
static int Run_TimeOf( void ) { rs_rankpos_s pos; return Rc( RS_HttpDataTimeOf( 42, "st1", 1, -1, &pos, &run_err ) ); }
static int Run_RankStats( void ) { int count, record; return Rc( RS_HttpDataRankStats( "st1", 1, -1, &count, &record, &run_err ) ); }
static int Run_RankOfTime( void ) { int rank; return Rc( RS_HttpDataRankOfTime( "st1", 1, -1, 12345, &rank, &run_err ) ); }
static int Run_RankAt( void ) { rs_rankpos_s pos; return Rc( RS_HttpDataRankAt( "st1", 1, -1, 3, &pos, &run_err ) ); }
static int Run_RankTies( void ) { rs_rankties_t out; return Rc( RS_HttpDataRankTies( "st1", 1, -1, 12345, &out, &run_err ) ); }
static int Run_Top( void ) { rs_ranklist_s list; return Rc( RS_HttpDataTopList( "st1", 1, -1, 7, 0, RS_DATA_RANK_ROWS, &list, &run_err ) ); }
static int Run_TopCombined( void ) { rs_topcombined_t out; return Rc( RS_HttpDataTopCombined( "st1", -1, 0, &out, &run_err ) ); }
static int Run_CountryCup( void ) { rs_countrycup_t out; return Rc( RS_HttpDataCountryCup( "st1", 1, -1, &out, &run_err ) ); }
static int Run_Feed( void ) { rs_feedrow_t rows[RS_DATA_RANK_ROWS]; int n; return Rc( RS_HttpDataRecordsFeed( "st", qtrue, 1, -1, 0, rows, &n, RS_DATA_RANK_ROWS, &run_err ) ); }
static int Run_Popular( void ) { rs_popularreq_t req; rs_popularrow_t rows[RS_DATA_PAGE_MAX]; int n; memset( &req, 0, sizeof( req ) ); req.kind = RS_POPULAR_MAP; req.days = 30; return Rc( RS_HttpDataPopular( &req, rows, &n, RS_DATA_PAGE_MAX, &run_err ) ); }
static int Run_Compare( void ) { rs_comparerow_t rows[RS_DATA_PAGE_MAX]; int n; return Rc( RS_HttpDataCompare( 42, 43, "st", 1, -1, RS_COMPARE_ORDER_BEST, 0, rows, &n, RS_DATA_PAGE_MAX, &run_err ) ); }
static int Run_RecentMaps( void ) { rs_recentmap_t rows[RS_DATA_PAGE_MAX]; int n; return Rc( RS_HttpDataRecentMaps( 0, rows, &n, RS_DATA_PAGE_MAX, &run_err ) ); }
static int Run_MapFind( void ) { rs_mapfind_req_t req; rs_mapfind_t out; memset( &req, 0, sizeof( req ) ); Q_strncpyz( req.term, "st", sizeof( req.term ) ); return Rc( RS_HttpDataMapFind( &req, &out, &run_err ) ); }
static int Run_MapInfo( void ) { rs_mapinfo_t out; return Rc( RS_HttpDataMapInfo( "st1", &out, &run_err ) ); }
static int Run_MapRates( void ) { rs_maprates_t out; return Rc( RS_HttpDataMapRates( "st1", &out, &run_err ) ); }
static int Run_MapRate( void ) { rs_maprate_t out; return Rc( RS_HttpDataMapRate( "st1", qfalse, 4, "1.2.3.4", &out, &run_err ) ); }
static int Run_MapRandom( void ) { rs_maprandom_req_t req; rs_maprandom_t out; memset( &req, 0, sizeof( req ) ); req.physic = -1; req.mode = -1; req.limit = 3; return Rc( RS_HttpDataMapRandom( &req, &out, &run_err ) ); }
static int Run_Servers( void ) { return Rc( RS_HttpDataServerList( &run_servers, &run_err ) ); }
static int Run_ServerStatus( void ) { return Rc( RS_HttpDataServerStatus( 3, &run_status, &run_err ) ); }
static int Run_Who( void ) { rs_whorow_t rows[RS_DATA_WHO_ROWS]; int n; return Rc( RS_HttpDataWho( 7, 0, rows, &n, RS_DATA_WHO_ROWS, &run_err ) ); }
static int Run_Submit( void ) {
	rs_record_t			rec;
	rs_record_result_t	result;

	memset( &rec, 0, sizeof( rec ) );
	rec.userid = 42;
	rec.mstime = 9999;
	rec.physic = 1;
	rec.mode = 0;
	Q_strncpyz( rec.map, "st1", sizeof( rec.map ) );
	Q_strncpyz( rec.name, "^1Alpha", sizeof( rec.name ) );
	return Rc( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &run_err ) );
}
static int Run_Ping( void ) { char version[128]; return Rc( RS_HttpDataPing( version, sizeof( version ), &run_err ) ); }

static const fixture_t fixtures[] = {
	{ "login start",		FX_LOGIN_START,		Run_LoginStart,		"/login/start" },
	{ "login cancel",		FX_OK,				Run_LoginCancel,	"/login/cancel" },
	{ "login poll",			FX_LOGIN_POLL,		Run_LoginPoll,		"/login/poll" },
	{ "touch login",		FX_OK,				Run_Touch,			"/user/touch-login" },
	{ "logout",				FX_OK,				Run_Logout,			"/user/logout" },
	{ "user find",			FX_USER_FIND,		Run_UserFind,		"/user/find" },
	{ "user info",			FX_USER_INFO,		Run_UserInfo,		"/user/info" },
	{ "user stats",			FX_USER_STATS,		Run_UserStats,		"/user/stats" },
	{ "user maplist",		FX_USER_MAPLIST,	Run_MapList,		"/user/maplist" },
	{ "user beaten",		FX_USER_BEATEN,		Run_Beaten,			"/user/beaten" },
	{ "user history",		FX_USER_HISTORY,	Run_History,		"/user/history" },
	{ "user aliases",		FX_USER_ALIASES,	Run_Aliases,		"/user/aliases" },
	{ "admin bits",			FX_ADMIN_BITS,		Run_AdminBits,		"/admin/bits" },
	{ "admin log",			FX_OK,				Run_AdminLog,		"/admin/log" },
	{ "time",				FX_RANKPOS,			Run_TimeOf,			"/time" },
	{ "rank stats",			FX_RANK_STATS,		Run_RankStats,		"/rank/stats" },
	{ "rank of time",		FX_RANK_OFTIME,		Run_RankOfTime,		"/rank/of-time" },
	{ "rank at",			FX_RANKPOS,			Run_RankAt,			"/rank/at" },
	{ "rank ties",			FX_RANK_TIES,		Run_RankTies,		"/rank/ties" },
	{ "top",				FX_TOP,				Run_Top,			"/top" },
	{ "top combined",		FX_TOP_COMBINED,	Run_TopCombined,	"/top/combined" },
	{ "country cup",		FX_COUNTRY_CUP,		Run_CountryCup,		"/country-cup" },
	{ "records feed",		FX_FEED,			Run_Feed,			"/records-feed" },
	{ "popular",			FX_POPULAR,			Run_Popular,		"/popular" },
	{ "compare",			FX_COMPARE,			Run_Compare,		"/compare" },
	{ "recent maps",		FX_RECENT_MAPS,		Run_RecentMaps,		"/maps/recent" },
	{ "map find",			FX_MAP_FIND,		Run_MapFind,		"/map/find" },
	{ "map info",			FX_MAP_INFO,		Run_MapInfo,		"/map/info" },
	{ "map rates",			FX_MAP_RATES,		Run_MapRates,		"/map/rates" },
	{ "map rate",			FX_MAP_RATE,		Run_MapRate,		"/map/rate" },
	{ "map random",			FX_MAP_RANDOM,		Run_MapRandom,		"/map/random" },
	{ "servers",			FX_SERVERS,			Run_Servers,		"/servers" },
	{ "server status",		FX_SERVER_STATUS,	Run_ServerStatus,	"/server/status" },
	{ "who",				FX_WHO,				Run_Who,			"/who" },
	{ "submit record",		FX_SUBMIT,			Run_Submit,			"/records/submit" },
	{ "ping",				FX_PING,			Run_Ping,			"/ping" },
	{ NULL, NULL, NULL, NULL }
};


/* ---- the happy path of every function ------------------------------------------------ */

static void TestHappy( void ) {
	const fixture_t	*fx;

	StartSession();
	for ( fx = fixtures; fx->name != NULL; fx++ ) {
		char want[300];

		Answer( 200, fx->body );
		mock_data_calls = 0;
		tests_run++;
		if ( fx->run() != RS_ERR_NONE ) {
			tests_failed++;
			printf( "FAIL %s: the canned answer is refused: %s\n", fx->name, run_err.text );
			continue;
		}
		CHECK_INT( mock_data_calls, 1 );
		snprintf( want, sizeof( want ), "https://q3df.org/api/ingame%s", fx->url );
		CHECK_STR( mock_last_url, want );
		CHECK_STR( mock_last_method, !strcmp( fx->url, "/servers" ) || !strcmp( fx->url, "/ping" ) ? "GET" : "POST" );
	}
}


static void TestParsedValues( void ) {
	StartSession();

	{	// login start
		rs_login_start_req_t	req;
		rs_login_start_res_t	res;

		memset( &req, 0, sizeof( req ) );
		Q_strncpyz( req.name, "B\xf6" "b", sizeof( req.name ) );
		Q_strncpyz( req.ip, "1.2.3.4", sizeof( req.ip ) );
		req.client_num = 3;
		req.cleanup = qtrue;
		Answer( 200, FX_LOGIN_START );
		CHECK( RS_HttpDataLoginStart( &req, &res, &run_err ) );
		CHECK_INT( res.id, 12 );
		CHECK_STR( res.code, "AB23CD45" );
		CHECK_STR( mock_last_body, "{\"name\":\"B\xc3\xb6" "b\",\"ip\":\"1.2.3.4\",\"client_num\":3,\"cleanup\":true}" );
		// a code with a character outside the alphabet is never shown to a player
		Answer( 200, "{\"id\":12,\"code\":\"AB23CD4O\",\"expires_in\":600}" );
		CHECK( !RS_HttpDataLoginStart( &req, &res, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_INTERNAL );
		CHECK_INT( res.id, 0 );
		Answer( 200, "{\"id\":12,\"code\":\"AB23CD4\",\"expires_in\":600}" );
		CHECK( !RS_HttpDataLoginStart( &req, &res, &run_err ) );
		Answer( 200, "{\"id\":12,\"code\":\"AB23CD456\",\"expires_in\":600}" );
		CHECK( !RS_HttpDataLoginStart( &req, &res, &run_err ) );
	}
	{	// login poll
		int						ids[4] = { 5, 6, 7, 8 };
		rs_login_poll_row_t		rows[RS_LOGIN_POLL_MAX];
		int						n = -1;

		Answer( 200, FX_LOGIN_POLL );
		CHECK( RS_HttpDataLoginPoll( 7, ids, 4, rows, &n, RS_LOGIN_POLL_MAX, &run_err ) );
		CHECK_STR( mock_last_body, "{\"ids\":[5,6,7,8]}" );
		CHECK_INT( n, 4 );
		CHECK_INT( rows[0].id, 5 );
		CHECK_INT( rows[0].kind, RS_LOGIN_POLL_APPLIED );
		CHECK_INT( rows[0].userid, 42 );
		CHECK_STR( rows[0].visname, "^2Caf\xe9" );
		CHECK_INT( rows[1].kind, RS_LOGIN_POLL_DENIED );
		CHECK_INT( rows[2].kind, RS_LOGIN_POLL_EXPIRED );
		CHECK_INT( rows[3].kind, RS_LOGIN_POLL_FAILED );

		// a row for a code that was not asked for, or twice, is hostile
		Answer( 200, "{\"rows\":[{\"id\":99,\"kind\":\"applied\",\"userid\":1,\"visname\":\"x\"}]}" );
		CHECK( !RS_HttpDataLoginPoll( 7, ids, 4, rows, &n, RS_LOGIN_POLL_MAX, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_INTERNAL );
		CHECK_INT( n, 0 );
		Answer( 200, "{\"rows\":[{\"id\":5,\"kind\":\"denied\"},{\"id\":5,\"kind\":\"applied\",\"userid\":1,\"visname\":\"x\"}]}" );
		CHECK( !RS_HttpDataLoginPoll( 7, ids, 4, rows, &n, RS_LOGIN_POLL_MAX, &run_err ) );
		// applied without a user
		Answer( 200, "{\"rows\":[{\"id\":5,\"kind\":\"applied\"}]}" );
		CHECK( !RS_HttpDataLoginPoll( 7, ids, 4, rows, &n, RS_LOGIN_POLL_MAX, &run_err ) );
		// more rows than the caller has room for
		Answer( 200, FX_LOGIN_POLL );
		CHECK( !RS_HttpDataLoginPoll( 7, ids, 4, rows, &n, 2, &run_err ) );
		// nothing to poll: no call
		mock_data_calls = 0;
		CHECK( RS_HttpDataLoginPoll( 7, ids, 0, rows, &n, RS_LOGIN_POLL_MAX, &run_err ) );
		CHECK_INT( mock_data_calls, 0 );
		// too many: refused before the call
		{
			int many[RS_LOGIN_POLL_MAX + 1];
			int i;

			for ( i = 0; i < RS_LOGIN_POLL_MAX + 1; i++ ) {
				many[i] = i + 1;
			}
			CHECK( !RS_HttpDataLoginPoll( 7, many, RS_LOGIN_POLL_MAX + 1, rows, &n, RS_LOGIN_POLL_MAX, &run_err ) );
			CHECK_INT( run_err.code, RS_ERR_BAD_REQUEST );
			CHECK_INT( mock_data_calls, 0 );
		}
	}
	{	// user find
		rs_userlookup_s out;

		Answer( 200, FX_USER_FIND );
		CHECK( RS_HttpDataUserFind( "al_p%", qfalse, &out, &run_err ) );
		CHECK_STR( mock_last_body, "{\"query\":\"al_p%\",\"by_id\":false}" );
		CHECK_INT( out.count, 2 );
		CHECK_INT( out.match[0].id, 3 );
		CHECK_STR( out.match[0].visname, "^1Alpha" );
		CHECK_STR( out.match[1].strip_visname, "Alp" );
		Answer( 200, "{\"matches\":[]}" );
		CHECK( RS_HttpDataUserFind( "zzz", qtrue, &out, &run_err ) );
		CHECK_INT( out.count, 0 );
		CHECK_STR( mock_last_body, "{\"query\":\"zzz\",\"by_id\":true}" );
		// no query: nobody, no call
		mock_data_calls = 0;
		CHECK( RS_HttpDataUserFind( "", qfalse, &out, &run_err ) );
		CHECK_INT( mock_data_calls, 0 );
		// eleven matches are more than the game keeps
		Answer( 200, "{\"matches\":[{\"id\":1,\"visname\":\"a\",\"strip_visname\":\"a\"},{\"id\":2,\"visname\":\"a\",\"strip_visname\":\"a\"},"
			"{\"id\":3,\"visname\":\"a\",\"strip_visname\":\"a\"},{\"id\":4,\"visname\":\"a\",\"strip_visname\":\"a\"},"
			"{\"id\":5,\"visname\":\"a\",\"strip_visname\":\"a\"},{\"id\":6,\"visname\":\"a\",\"strip_visname\":\"a\"},"
			"{\"id\":7,\"visname\":\"a\",\"strip_visname\":\"a\"},{\"id\":8,\"visname\":\"a\",\"strip_visname\":\"a\"},"
			"{\"id\":9,\"visname\":\"a\",\"strip_visname\":\"a\"},{\"id\":10,\"visname\":\"a\",\"strip_visname\":\"a\"},"
			"{\"id\":11,\"visname\":\"a\",\"strip_visname\":\"a\"}]}" );
		CHECK( !RS_HttpDataUserFind( "a", qfalse, &out, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_INTERNAL );
		CHECK_INT( out.count, 0 );
		// a query longer than the API takes is cut, not refused
		{
			char	longQuery[200];

			memset( longQuery, 'a', sizeof( longQuery ) - 1 );
			longQuery[sizeof( longQuery ) - 1] = '\0';
			Answer( 200, "{\"matches\":[]}" );
			CHECK( RS_HttpDataUserFind( longQuery, qfalse, &out, &run_err ) );
			CHECK( strlen( mock_last_body ) < 120 );
		}
	}
	{	// user info and stats
		rs_userinfo_t	info;
		rs_userstat_t	stats[RS_DATA_USER_STATS_MAX];
		int				n = -1;

		Answer( 200, FX_USER_INFO );
		CHECK( RS_HttpDataUserInfo( 42, &info, &run_err ) );
		CHECK_STR( mock_last_body, "{\"user_id\":42}" );
		CHECK( info.found );
		CHECK_STR( info.visname, "^3Bob" );
		CHECK_STR( info.country, "DE" );
		CHECK_INT( info.total, 17 );
		// a user id of 0 is a player that is not logged in: found false, no call
		mock_data_calls = 0;
		CHECK( RS_HttpDataUserInfo( 0, &info, &run_err ) );
		CHECK( !info.found );
		CHECK_INT( mock_data_calls, 0 );

		Answer( 200, FX_USER_STATS );
		CHECK( RS_HttpDataUserStats( 42, stats, &n, RS_DATA_USER_STATS_MAX, &run_err ) );
		CHECK_INT( n, 2 );
		CHECK_INT( stats[0].physic, 1 );
		CHECK_INT( stats[0].mode, -1 );
		CHECK_INT( stats[0].count, 10 );
		CHECK_INT( stats[0].records, 2 );
		CHECK_INT( stats[0].top3, 4 );
		CHECK_INT( stats[0].top5, 6 );
		CHECK( stats[0].averank == 7.25 );
		CHECK_INT( stats[1].mode, 3 );
		CHECK( stats[1].averank == 4.0 );
	}
	{	// user lists
		rs_usermaprow_t		rows[RS_DATA_PAGE_MAX];
		rs_userbeatenrow_t	beaten[RS_DATA_PAGE_MAX];
		rs_userhistory_t	history;
		rs_useralias_t		aliases[RS_DATA_PAGE_MAX];
		int					n = -1;

		Answer( 200, FX_USER_MAPLIST );
		CHECK( RS_HttpDataUserMapList( 42, 1, -1, RS_USER_LIST_MOSTIMPROVED, 20, rows, &n, 5, &run_err ) );
		CHECK_STR( mock_last_body, "{\"user_id\":42,\"physic\":1,\"mode\":-1,\"kind\":\"mostimproved\",\"startat\":20,\"limit\":5}" );
		CHECK_INT( n, 2 );
		CHECK_STR( rows[0].map, "st1" );
		CHECK_INT( rows[0].mstime, 12345 );
		CHECK_INT( rows[0].ts, 1700000000 );
		CHECK_INT( rows[0].dfrank, 3 );
		CHECK_INT( rows[0].dfcnt, 40 );
		CHECK_INT( rows[0].extra, -5 );
		// more rows than the limit asked for
		CHECK( !RS_HttpDataUserMapList( 42, 1, -1, RS_USER_LIST_BEST, 0, rows, &n, 1, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_INTERNAL );
		CHECK_INT( n, 0 );
		// every kind has a name; RECENTBEATEN and TIEDRANKS are not map lists
		CHECK( !RS_HttpDataUserMapList( 42, 1, -1, RS_USER_LIST_TIEDRANKS, 0, rows, &n, 5, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_BAD_REQUEST );
		// a start above the API bound is clamped
		Answer( 200, "{\"rows\":[]}" );
		CHECK( RS_HttpDataUserMapList( 42, 1, -1, RS_USER_LIST_BEST, 999999, rows, &n, 5, &run_err ) );
		CHECK( strstr( mock_last_body, "\"startat\":3000" ) != NULL );
		CHECK( RS_HttpDataUserMapList( 42, 1, -1, RS_USER_LIST_BEST, -4, rows, &n, 500, &run_err ) );
		CHECK( strstr( mock_last_body, "\"startat\":0" ) != NULL && strstr( mock_last_body, "\"limit\":16" ) != NULL );

		Answer( 200, FX_USER_BEATEN );
		CHECK( RS_HttpDataUserBeaten( 42, 1, -1, qtrue, 0, beaten, &n, RS_DATA_PAGE_MAX, &run_err ) );
		CHECK( strstr( mock_last_body, "\"tied\":true" ) != NULL );
		CHECK_INT( n, 1 );
		CHECK_STR( beaten[0].visname, "^4Zed" );
		CHECK_STR( beaten[0].strip_visname, "Zed" );
		CHECK_INT( beaten[0].dfrank, 2 );

		Answer( 200, FX_USER_HISTORY );
		CHECK( RS_HttpDataUserHistory( 42, "st1", 1, -1, 0, RS_DATA_PAGE_MAX, &history, &run_err ) );
		CHECK_INT( history.count, 2 );
		CHECK_INT( history.countNow, 41 );
		CHECK_INT( history.row[0].mstime, 12345 );
		CHECK_INT( history.row[0].dfranknow, 4 );
		CHECK_INT( history.row[1].dfcnt, 30 );

		Answer( 200, FX_USER_ALIASES );
		CHECK( RS_HttpDataUserAliases( 42, 0, aliases, &n, RS_DATA_PAGE_MAX, &run_err ) );
		CHECK_INT( n, 2 );
		CHECK_STR( aliases[0].nickname, "^1Old" );
		CHECK_INT( aliases[0].count, 9 );

		// no limit, no call
		mock_data_calls = 0;
		CHECK( RS_HttpDataUserAliases( 42, 0, aliases, &n, 0, &run_err ) );
		CHECK_INT( n, 0 );
		CHECK_INT( mock_data_calls, 0 );
	}
	{	// admin
		unsigned int bits = 1;

		Answer( 200, FX_ADMIN_BITS );
		CHECK( RS_HttpDataAdminBits( 42, 7, &bits, &run_err ) );
		CHECK( bits == 4294967295u );
		Answer( 200, "{\"bits\":0}" );
		CHECK( RS_HttpDataAdminBits( 42, 7, &bits, &run_err ) );
		CHECK( bits == 0 );
		Answer( 200, "{\"bits\":4294967296}" );
		CHECK( !RS_HttpDataAdminBits( 42, 7, &bits, &run_err ) );
		CHECK( bits == 0 );
		Answer( 200, "{\"bits\":-1}" );
		CHECK( !RS_HttpDataAdminBits( 42, 7, &bits, &run_err ) );

		Answer( 200, FX_OK );
		CHECK( RS_HttpDataAdminLog( 42, 7, 3, "map st\xe9" "1", &run_err ) );
		CHECK_STR( mock_last_body, "{\"user_id\":42,\"access_id\":3,\"parameter\":\"map st\xc3\xa9" "1\"}" );
		// a parameter of 400 characters is cut at the 320 of the schema
		{
			char	longParam[401];

			memset( longParam, 'p', 400 );
			longParam[400] = '\0';
			CHECK( RS_HttpDataAdminLog( 42, 7, 3, longParam, &run_err ) );
			CHECK( strlen( mock_last_body ) < 400 );
		}
		// 320 characters above ASCII are 640 bytes of UTF-8 and go out whole
	{
		char	param[321];
		char	*start;

		memset( param, '\xe9', 320 );
		param[320] = '\0';
		Answer( 200, FX_OK );
		CHECK( RS_HttpDataAdminLog( 42, 7, 3, param, &run_err ) );
		start = strstr( mock_last_body, "\"parameter\":\"" );
		CHECK( start != NULL && strlen( start ) >= 640 );
	}
	// "ok":false is not success
		Answer( 200, "{\"ok\":false}" );
		CHECK( !RS_HttpDataAdminLog( 42, 7, 3, "x", &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_INTERNAL );
	}
	{	// ranks
		rs_rankpos_s	pos;
		rs_rankties_t	ties;
		rs_ranklist_s	list;
		int				count = -1, record = -1, rank = -1;

		Answer( 200, FX_RANKPOS );
		CHECK( RS_HttpDataTimeOf( 42, "st1", 1, 0, &pos, &run_err ) );
		CHECK_STR( mock_last_body, "{\"map\":\"st1\",\"physic\":1,\"mode\":0,\"user_id\":42}" );
		CHECK( pos.found );
		CHECK_INT( pos.mstime, 12345 );
		CHECK_INT( pos.dfrank, 3 );
		CHECK_INT( pos.count, 40 );
		CHECK_INT( pos.record, 9999 );
		CHECK_INT( pos.timestamp, 1700000000 );
		Answer( 200, "{\"found\":false,\"mstime\":0,\"dfrank\":0,\"count\":40,\"record\":9999,\"timestamp\":0}" );
		CHECK( RS_HttpDataRankAt( "st1", 1, 0, 99, &pos, &run_err ) );
		CHECK( !pos.found );
		CHECK_INT( pos.count, 40 );
		CHECK( strstr( mock_last_body, "\"rank\":99" ) != NULL );
		// a player that is not logged in: found false, no call
		mock_data_calls = 0;
		CHECK( RS_HttpDataTimeOf( 0, "st1", 1, 0, &pos, &run_err ) );
		CHECK( !pos.found );
		CHECK_INT( mock_data_calls, 0 );
		// an unusable ruleset is refused before the call
		CHECK( !RS_HttpDataTimeOf( 42, "st1", 2, 0, &pos, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_BAD_REQUEST );
		CHECK( !RS_HttpDataTimeOf( 42, "", 1, 0, &pos, &run_err ) );
		CHECK( !RS_HttpDataTimeOf( 42, "st1", 1, 9, &pos, &run_err ) );
		CHECK_INT( mock_data_calls, 0 );

		Answer( 200, FX_RANK_STATS );
		CHECK( RS_HttpDataRankStats( "st1", 1, -1, &count, &record, &run_err ) );
		CHECK_INT( count, 40 );
		CHECK_INT( record, 9999 );
		Answer( 200, FX_RANK_OFTIME );
		CHECK( RS_HttpDataRankOfTime( "st1", 1, -1, 12345, &rank, &run_err ) );
		CHECK_INT( rank, 4 );
		Answer( 200, "{\"rank\":0}" );
		CHECK( !RS_HttpDataRankOfTime( "st1", 1, -1, 12345, &rank, &run_err ) );
		CHECK( !RS_HttpDataRankOfTime( "st1", 1, -1, -1, &rank, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_BAD_REQUEST );

		Answer( 200, FX_RANK_TIES );
		CHECK( RS_HttpDataRankTies( "st1", 1, -1, 12345, &ties, &run_err ) );
		CHECK_INT( ties.count, 3 );
		CHECK_STR( ties.visname[0], "^1A" );
		CHECK_STR( ties.visname[2], "C" );

		Answer( 200, FX_TOP );
		CHECK( RS_HttpDataTopList( "st1", 1, -1, 7, 10, 10, &list, &run_err ) );
		CHECK_STR( mock_last_body, "{\"map\":\"st1\",\"physic\":1,\"mode\":-1,\"loggedin\":true,\"startat\":10,\"limit\":10}" );
		CHECK_INT( list.count, 2 );
		CHECK_INT( list.row[0].mstime, 9999 );
		CHECK_INT( list.row[0].dfrank, 1 );
		CHECK_INT( list.row[0].userid, 3 );
		CHECK_INT( list.row[0].defrag_version, 19108 );
		CHECK_STR( list.row[0].visname, "^1Alpha" );
		CHECK_STR( list.row[0].country, "DE" );
		CHECK( RS_HttpDataTopList( "st1", 1, -1, 0, 0, 10, &list, &run_err ) );
		CHECK( strstr( mock_last_body, "\"loggedin\":false" ) != NULL );
		// the global list: 11 rows are one more than a page
		{
			char	big[4096];
			int		i;

			strcpy( big, "{\"rows\":[" );
			for ( i = 0; i < 11; i++ ) {
				strcat( big, i ? "," FX_ROW : FX_ROW );
			}
			strcat( big, "]}" );
			Answer( 200, big );
			CHECK( !RS_HttpDataTopList( "st1", 1, -1, 0, 0, 10, &list, &run_err ) );
			CHECK_INT( run_err.code, RS_ERR_INTERNAL );
			CHECK_INT( list.count, 0 );
		}
	}
	{	// top combined, country cup, feed, popular, compare, recent maps
		rs_topcombined_t	combined;
		rs_countrycup_t		cup;
		rs_feedrow_t		feed[RS_DATA_RANK_ROWS];
		rs_popularreq_t		popular;
		rs_popularrow_t		popularRows[RS_DATA_PAGE_MAX];
		rs_comparerow_t		compare[RS_DATA_PAGE_MAX];
		rs_recentmap_t		maps[RS_DATA_PAGE_MAX];
		int					n = -1;

		Answer( 200, FX_TOP_COMBINED );
		CHECK( RS_HttpDataTopCombined( "st1", -1, 0, &combined, &run_err ) );
		CHECK_STR( mock_last_body, "{\"map\":\"st1\",\"mode\":-1,\"startat\":0}" );
		CHECK_INT( combined.record, 20000 );
		CHECK_INT( combined.count, 1 );
		CHECK_INT( combined.row[0].total, 20000 );
		CHECK_STR( combined.row[0].country, "AT" );

		Answer( 200, FX_COUNTRY_CUP );
		CHECK( RS_HttpDataCountryCup( "st1", 1, -1, &cup, &run_err ) );
		CHECK_INT( cup.count, 2 );
		CHECK_STR( cup.entry[0].code, "DE" );
		CHECK_INT( cup.entry[0].rank[0], 1 );
		CHECK_INT( cup.entry[0].rank[2], 8 );
		CHECK_STR( cup.entry[1].code, "PL" );
		// two ranks instead of three
		Answer( 200, "{\"entries\":[{\"code\":\"DE\",\"ranks\":[1,2]}]}" );
		CHECK( !RS_HttpDataCountryCup( "st1", 1, -1, &cup, &run_err ) );
		CHECK_INT( cup.count, 0 );

		Answer( 200, FX_FEED );
		CHECK( RS_HttpDataRecordsFeed( "st", qtrue, 1, -1, 0, feed, &n, RS_DATA_RANK_ROWS, &run_err ) );
		CHECK_STR( mock_last_body, "{\"map_like\":\"st\",\"ruleset\":true,\"physic\":1,\"mode\":-1,\"startat\":0,\"limit\":10}" );
		CHECK_INT( n, 1 );
		CHECK_INT( feed[0].dfrank, 1 );
		CHECK_INT( feed[0].count, 40 );
		CHECK_STR( feed[0].map, "st1" );
		CHECK( RS_HttpDataRecordsFeed( "", qfalse, 0, 0, 0, feed, &n, RS_DATA_RANK_ROWS, &run_err ) );
		CHECK_STR( mock_last_body, "{\"map_like\":\"\",\"ruleset\":false,\"startat\":0,\"limit\":10}" );

		memset( &popular, 0, sizeof( popular ) );
		popular.kind = RS_POPULAR_MODE;
		popular.days = 30;
		popular.ctf = qtrue;
		popular.ruleset = qtrue;
		popular.physic = 1;
		popular.mode = 2;
		popular.startat = 16;
		Answer( 200, FX_POPULAR );
		CHECK( RS_HttpDataPopular( &popular, popularRows, &n, RS_DATA_PAGE_MAX, &run_err ) );
		CHECK_STR( mock_last_body, "{\"kind\":\"mode\",\"days\":30,\"ctf\":true,\"ruleset\":true,\"physic\":1,\"mode\":2,\"startat\":16,\"limit\":16}" );
		CHECK_INT( n, 2 );
		CHECK_STR( popularRows[0].name, "st1" );
		CHECK_INT( popularRows[0].count, 50 );
		CHECK_INT( popularRows[1].physic, 1 );
		CHECK_INT( popularRows[1].mode, -1 );
		popular.kind = (rs_popular_kind_t)9;
		CHECK( !RS_HttpDataPopular( &popular, popularRows, &n, RS_DATA_PAGE_MAX, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_BAD_REQUEST );

		Answer( 200, FX_COMPARE );
		CHECK( RS_HttpDataCompare( 42, 43, "st", 1, -1, RS_COMPARE_ORDER_WORST, 0, compare, &n, RS_DATA_PAGE_MAX, &run_err ) );
		CHECK_STR( mock_last_body, "{\"user_id1\":42,\"user_id2\":43,\"map_like\":\"st\",\"physic\":1,\"mode\":-1,\"order\":\"worst\",\"startat\":0,\"limit\":16}" );
		CHECK_INT( n, 1 );
		CHECK_INT( compare[0].mstime1, 9000 );
		CHECK_INT( compare[0].mstime2, 9500 );
		CHECK( !RS_HttpDataCompare( 0, 43, "", 1, -1, RS_COMPARE_ORDER_WORST, 0, compare, &n, RS_DATA_PAGE_MAX, &run_err ) );
		CHECK( !RS_HttpDataCompare( 42, 43, "", 1, -1, (rs_compare_order_t)7, 0, compare, &n, RS_DATA_PAGE_MAX, &run_err ) );

		Answer( 200, FX_RECENT_MAPS );
		CHECK( RS_HttpDataRecentMaps( 0, maps, &n, RS_DATA_PAGE_MAX, &run_err ) );
		CHECK_INT( n, 1 );
		CHECK_STR( maps[0].longname, "Strafe Test 1" );
		CHECK_STR( maps[0].author, "Me" );
	}
	{	// maps
		rs_mapfind_req_t	req;
		rs_mapfind_t		found;
		rs_mapinfo_t		info;
		rs_maprates_t		rates;
		rs_maprate_t		vote;
		rs_maprandom_req_t	randomReq;
		rs_maprandom_t		randomOut;

		memset( &req, 0, sizeof( req ) );
		Q_strncpyz( req.term, "st", sizeof( req.term ) );
		req.featureCount = 2;
		req.feature[0].kind = RS_FEATURE_WEAPONS;
		req.feature[0].bit = 4;
		req.feature[1].kind = RS_FEATURE_FUNCS;
		req.feature[1].bit = 64;
		req.feature[1].exclude = qtrue;
		req.random = qtrue;
		req.startat = 12;
		Answer( 200, FX_MAP_FIND );
		CHECK( RS_HttpDataMapFind( &req, &found, &run_err ) );
		CHECK_STR( mock_last_body, "{\"term\":\"st\",\"features\":[{\"kind\":\"weapons\",\"bit\":4,\"exclude\":false},"
			"{\"kind\":\"funcs\",\"bit\":64,\"exclude\":true}],\"random\":true,\"startat\":12}" );
		CHECK_INT( found.total, 30 );
		CHECK_INT( found.count, 2 );
		CHECK_STR( found.row[1].map, "st2" );
		CHECK_INT( found.row[1].records, 7 );
		req.feature[0].bit = 0;
		CHECK( !RS_HttpDataMapFind( &req, &found, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_BAD_REQUEST );

		Answer( 200, FX_MAP_INFO );
		CHECK( RS_HttpDataMapInfo( "st1", &info, &run_err ) );
		CHECK( info.found );
		CHECK_STR( info.name, "st1" );
		CHECK_STR( info.longname, "Strafe Test 1" );
		CHECK_INT( info.weapons, 2 );
		CHECK_INT( info.items, 4 );
		CHECK_INT( info.funcs, 8 );
		CHECK_STR( info.created, "2020-01-02 03:04:05" );

		Answer( 200, FX_MAP_RATES );
		CHECK( RS_HttpDataMapRates( "st1", &rates, &run_err ) );
		CHECK( rates.found );
		CHECK_STR( rates.ratecount, "12" );
		CHECK_STR( rates.rateavg, "4.25" );
		CHECK_STR( rates.skillavg, "2.5" );

		Answer( 200, FX_MAP_RATE );
		CHECK( RS_HttpDataMapRate( "st1", qtrue, 4, "1.2.3.4", &vote, &run_err ) );
		CHECK_STR( mock_last_body, "{\"map\":\"st1\",\"skill\":true,\"value\":4,\"addr\":\"1.2.3.4\"}" );
		CHECK_INT( vote.outcome, RS_RATE_VOTED );
		CHECK_STR( vote.rates.ratecount, "12" );
		Answer( 200, "{\"outcome\":\"nomap\"}" );
		CHECK( RS_HttpDataMapRate( "nope", qfalse, 4, "1.2.3.4", &vote, &run_err ) );
		CHECK_INT( vote.outcome, RS_RATE_NOMAP );
		Answer( 200, "{\"outcome\":\"already\",\"rates\":" FX_MAP_RATES "}" );
		CHECK( RS_HttpDataMapRate( "st1", qfalse, 4, "1.2.3.4", &vote, &run_err ) );
		CHECK_INT( vote.outcome, RS_RATE_ALREADY );
		// "voted" without the rating block, an unknown outcome
		Answer( 200, "{\"outcome\":\"voted\"}" );
		CHECK( !RS_HttpDataMapRate( "st1", qfalse, 4, "1.2.3.4", &vote, &run_err ) );
		Answer( 200, "{\"outcome\":\"maybe\"}" );
		CHECK( !RS_HttpDataMapRate( "st1", qfalse, 4, "1.2.3.4", &vote, &run_err ) );
		CHECK( !RS_HttpDataMapRate( "st1", qfalse, 6, "1.2.3.4", &vote, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_BAD_REQUEST );

		memset( &randomReq, 0, sizeof( randomReq ) );
		randomReq.physic = 1;
		randomReq.mode = -1;
		randomReq.ctf = qtrue;
		randomReq.limit = 3;
		Answer( 200, FX_MAP_RANDOM );
		CHECK( RS_HttpDataMapRandom( &randomReq, &randomOut, &run_err ) );
		CHECK_STR( mock_last_body, "{\"physic\":1,\"mode\":-1,\"ctf\":true,\"limit\":3}" );
		CHECK_INT( randomOut.count, 1 );
		CHECK_STR( randomOut.row[0].map, "st1" );
	}
	{	// servers
		rs_whorow_t	who[RS_DATA_WHO_ROWS];
		int			n = -1;

		Answer( 200, FX_SERVERS );
		CHECK( RS_HttpDataServerList( &run_servers, &run_err ) );
		CHECK_INT( run_servers.count, 1 );
		CHECK_INT( run_servers.row[0].server_id, 3 );
		CHECK_STR( run_servers.row[0].name, "^1Srv" );
		CHECK_STR( run_servers.row[0].address, "1.2.3.4:27961" );
		CHECK_INT( run_servers.row[0].players, 5 );
		CHECK( mock_last_body[0] == '\0' );

		Answer( 200, FX_SERVER_STATUS );
		CHECK( RS_HttpDataServerStatus( 3, &run_status, &run_err ) );
		CHECK_STR( mock_last_body, "{\"server_id\":3}" );
		CHECK( run_status.found );
		CHECK_INT( run_status.curPlayers, 2 );
		CHECK_INT( run_status.speedAward, 1200 );
		CHECK_STR( run_status.speedAwardName, "Fast" );
		CHECK_INT( run_status.playerCount, 2 );
		CHECK( run_status.player[0].loggedIn && !run_status.player[0].spectator );
		CHECK( !run_status.player[1].loggedIn && run_status.player[1].spectator );
		CHECK_INT( run_status.player[0].mstime, 8000 );

		Answer( 200, FX_WHO );
		CHECK( RS_HttpDataWho( 0, 0, who, &n, RS_DATA_WHO_ROWS, &run_err ) );
		CHECK_STR( mock_last_body, "{\"all\":true,\"startat\":0,\"limit\":16}" );
		CHECK_INT( n, 1 );
		CHECK_INT( who[0].userid, 42 );
		CHECK_STR( who[0].name_colors, "^1Alp^7ha" );
		CHECK( RS_HttpDataWho( 7, 0, who, &n, RS_DATA_WHO_ROWS, &run_err ) );
		CHECK( strstr( mock_last_body, "\"all\":false" ) != NULL );
	}
	{	// ping
		char version[64];

		Answer( 200, FX_PING );
		CHECK( RS_HttpDataPing( version, sizeof( version ), &run_err ) );
		CHECK_STR( version, "q3df.org ingame api 1" );
		Answer( 200, "{\"api\":2,\"backend\":\"x\",\"time\":1}" );
		CHECK( !RS_HttpDataPing( version, sizeof( version ), &run_err ) );
	}
	{	// no password login on this backend
		rs_login_password_res_t res;

		mock_data_calls = 0;
		CHECK( !RS_HttpDataLoginPassword( "u", "p", 7, &res, &run_err ) );
		CHECK_INT( run_err.code, RS_ERR_UNCONFIGURED );
		CHECK_INT( mock_data_calls, 0 );
	}
}


static void TestSubmit( void ) {
	rs_record_t			rec;
	rs_record_result_t	result;
	rs_err_t			err;

	StartSession();
	memset( &rec, 0, sizeof( rec ) );
	rec.clientNum = 5;
	rec.userid = 42;
	rec.mstime = 9999;
	rec.physic = 1;
	rec.mode = 0;
	rec.defrag_version = 19108;
	rec.age_seconds = 125;
	Q_strncpyz( rec.name, "^1Al\xe9ha", sizeof( rec.name ) );
	Q_strncpyz( rec.map, "st1", sizeof( rec.map ) );
	Q_strncpyz( rec.userinfo, "\\name\\Al\xe9ha\\rate\\25000", sizeof( rec.userinfo ) );

	Answer( 200, FX_SUBMIT );
	CHECK( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_STR( mock_last_body,
		"{\"id\":\"00112233445566778899aabbccddeeff\",\"client_num\":5,\"user_id\":42,\"mstime\":9999,\"mode\":0,\"physic\":1,"
		"\"defrag_version\":19108,\"name\":\"^1Al\xc3\xa9ha\",\"map\":\"st1\",\"userinfo\":\"\\\\name\\\\Al\xc3\xa9ha\\\\rate\\\\25000\","
		"\"age_seconds\":125}" );
	CHECK_STR( mock_last_url, "https://q3df.org/api/ingame/records/submit" );
	CHECK_INT( result.count, 1 );
	CHECK_STR( result.line[0], "^1Alpha^7 you are now rank 2 of 40 with 0:09.999 [-0.100]" );
	CHECK( !result.replayed );

	// a replayed answer carries the stored announcements; Latin1 text and a line over the Latin1 range
	Answer( 200, "{\"result\":\"created\",\"rank\":1,\"count\":1,\"announcements\":[\"caf\\u00e9 \\u20ac\"],\"replayed\":true}" );
	CHECK( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK( result.replayed );
	CHECK_STR( result.line[0], "caf\xe9 ?" );

	// skipped: no announcement, still success (the record is done)
	Answer( 200, "{\"result\":\"skipped\",\"reason\":\"not_faster\",\"rank\":null,\"count\":null,\"announcements\":[],\"replayed\":false}" );
	CHECK( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_INT( result.count, 0 );

	// a full userinfo (1023 characters, all above ASCII = 2046 bytes of UTF-8) and the
	// longest name and map are sent whole, not cut by a small conversion buffer
	{
		rs_record_t	big = rec;
		const char	*userinfo;

		memset( big.userinfo, '\xe9', MAX_INFO_STRING - 1 );
		big.userinfo[MAX_INFO_STRING - 1] = '\0';
		memset( big.name, '\xe9', RS_DATA_RECORD_NAME_LEN - 1 );
		big.name[RS_DATA_RECORD_NAME_LEN - 1] = '\0';
		Answer( 200, FX_SUBMIT );
		CHECK( RS_HttpDataSubmitRecord( &big, "00112233445566778899aabbccddeeff", &result, &err ) );
		userinfo = strstr( mock_last_body, "\"userinfo\":\"" );
		CHECK( userinfo != NULL );
		if ( userinfo != NULL ) {
			const char *end = strchr( userinfo + 12, '"' );

			CHECK( end != NULL && end - ( userinfo + 12 ) == 2 * ( MAX_INFO_STRING - 1 ) );
		}
		CHECK( strstr( mock_last_body, "\"name\":\"\xc3\xa9" ) != NULL );
	}

	// the age is capped at the 7 days of the schema, never negative
	rec.age_seconds = 99999999;
	Answer( 200, FX_SUBMIT );
	CHECK( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK( strstr( mock_last_body, "\"age_seconds\":604800" ) != NULL );
	rec.age_seconds = -3;
	CHECK( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK( strstr( mock_last_body, "\"age_seconds\":0" ) != NULL );
	rec.age_seconds = 0;

	// records that the API would answer with a 400 are refused locally (final, no call)
	mock_data_calls = 0;
	CHECK( !RS_HttpDataSubmitRecord( &rec, "short", &result, &err ) );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "0011223344556677889900aabbccddZZ", &result, &err ) );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899AABBCCDDEEFF", &result, &err ) );	// upper case
	rec.userid = 0;
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	rec.userid = 42;
	rec.mode = 9;
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	rec.mode = 0;
	rec.physic = 2;
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	rec.physic = 1;
	CHECK_INT( mock_data_calls, 0 );

	// the answers of the API server
	Answer( 429, "{\"error\":{\"code\":\"rate_limited\",\"text\":\"slow\"}}" );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	Answer( 500, "{\"error\":{\"code\":\"internal\",\"text\":\"boom\"}}" );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	CHECK( !RS_HttpDataIsDown() );		// a bug of one endpoint is no outage
	Answer( 409, "{\"error\":{\"code\":\"id_conflict\",\"text\":\"used\"}}" );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	Answer( 400, "{\"error\":{\"code\":\"bad_request\",\"text\":\"mode\"}}" );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	Answer( 503, "{\"error\":{\"code\":\"unavailable\",\"text\":\"db\"}}" );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( err.limited );
	// a timeout is UNAVAILABLE without the limit
	StartSession();
	mock_fail = qtrue;
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( !err.limited );
	mock_fail = qfalse;

	// announcements: five lines (more than the schema) and a non string are refused
	StartSession();
	Answer( 200, "{\"result\":\"improved\",\"announcements\":[\"1\",\"2\",\"3\",\"4\",\"5\"],\"replayed\":false}" );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
	CHECK_INT( result.count, 0 );
	Answer( 200, "{\"result\":\"improved\",\"announcements\":[1],\"replayed\":false}" );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	Answer( 200, "{\"result\":\"improved\",\"announcements\":[],\"replayed\":false}" );
	CHECK( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	Answer( 200, "{\"result\":\"improved\",\"announcements\":[]}" );		// replayed is required
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	Answer( 200, "{\"result\":\"deleted\",\"announcements\":[],\"replayed\":false}" );
	CHECK( !RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	// a 900 character line is kept in the buffer (cut to the buffer, never past it)
	{
		char	*line = (char *)malloc( 4000 );
		char	*answer = (char *)malloc( 5000 );

		memset( line, 'x', 2000 );
		line[2000] = '\0';
		snprintf( answer, 5000, "{\"result\":\"improved\",\"announcements\":[\"%s\"],\"replayed\":false}", line );
		Answer( 200, answer );
		CHECK( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
		CHECK_INT( (int)strlen( result.line[0] ), RS_DATA_ANNOUNCE_LEN - 1 );
		free( line );
		free( answer );
	}
	// control characters of a hostile line never reach the chat
	Answer( 200, "{\"result\":\"improved\",\"announcements\":[\"a\\nb\\u0001c\\\"d\"],\"replayed\":false}" );
	CHECK( RS_HttpDataSubmitRecord( &rec, "00112233445566778899aabbccddeeff", &result, &err ) );
	CHECK( strchr( result.line[0], '\n' ) == NULL && strchr( result.line[0], '\x01' ) == NULL );
}


/* ---- errors of the API server through the data functions -------------------------------- */

static void TestErrors( void ) {
	rs_rankpos_s	pos;
	rs_err_t		err;

	StartSession();
	Answer( 429, "{\"error\":{\"code\":\"rate_limited\",\"text\":\"slow\"}}" );
	CHECK( !RS_HttpDataTimeOf( 42, "st1", 1, 0, &pos, &err ) );
	CHECK_INT( err.code, RS_ERR_RATE_LIMITED );
	Answer( 501, "{\"error\":{\"code\":\"unconfigured\",\"text\":\"x\"}}" );
	CHECK( !RS_HttpDataTimeOf( 42, "st1", 1, 0, &pos, &err ) );
	CHECK_INT( err.code, RS_ERR_UNCONFIGURED );
	Answer( 404, "<html>nope</html>" );
	CHECK( !RS_HttpDataTimeOf( 42, "st1", 1, 0, &pos, &err ) );
	CHECK_INT( err.code, RS_ERR_BAD_REQUEST );
	Answer( 500, "{\"error\":{\"code\":\"internal\",\"text\":\"boom\"}}" );
	CHECK( !RS_HttpDataTimeOf( 42, "st1", 1, 0, &pos, &err ) );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
	CHECK( !pos.found );
	StartSession();
	Answer( 503, "{\"error\":{\"code\":\"unavailable\",\"text\":\"db\"}}" );
	CHECK( !RS_HttpDataTimeOf( 42, "st1", 1, 0, &pos, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( RS_HttpDataIsDown() );
	// the breaker: the next call does not reach the transport
	{
		int before = mock_data_calls;

		CHECK( !RS_HttpDataTimeOf( 42, "st1", 1, 0, &pos, &err ) );
		CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
		CHECK_INT( mock_data_calls, before );
	}
	StartSession();
	mock_fail = qtrue;
	CHECK( !RS_HttpDataTimeOf( 42, "st1", 1, 0, &pos, &err ) );
	CHECK_INT( err.code, RS_ERR_UNAVAILABLE );
	CHECK( RS_HttpDataIsDown() );
	CHECK_INT( RS_HttpDataDownSeconds(), 0 );
	mock_fail = qfalse;
}


/* ---- hostile answers -------------------------------------------------------------------- */

static unsigned int fuzz_state = 12345;

static unsigned int FuzzNext( void ) {
	fuzz_state = fuzz_state * 1664525u + 1013904223u;
	return fuzz_state >> 8;
}

// success or INTERNAL, never anything else and never a crash
static void CheckOutcome( const fixture_t *fx, const char *what ) {
	int rc = fx->run();

	tests_run++;
	if ( rc != RS_ERR_NONE && rc != RS_ERR_INTERNAL ) {
		tests_failed++;
		printf( "FAIL %s (%s): error code %d (%s)\n", fx->name, what, rc, run_err.text );
	}
}

// every scalar (number, string, bool, null) of the fixture replaced by hostile
// values, found by position in the text: a scalar follows ':' '[' or ','.  The
// keys follow '{' or ',' as well and get replaced too, which breaks the document
// in another way the parser has to survive.
static void MutateLeaves( const fixture_t *fx ) {
	static const char *const	hostile[] = {
		"\"str\"", "null", "true", "false", "-1", "0", "1.5", "2147483648", "4294967296", "-2147483649",
		"1e999", "-1e999", "1e-999", "{}", "[]", "\"\"", "[1,2,3]", "{\"a\":1}", "9007199254740993", "-0"
	};
	const char	*text = fx->body;
	int			len = (int)strlen( text );
	int			hostileCount = (int)( sizeof( hostile ) / sizeof( hostile[0] ) );
	int			pos;

	for ( pos = 1; pos < len; pos++ ) {
		char	c = text[pos];
		int		start = pos;
		int		end;
		int		h;

		if ( text[pos - 1] != ':' && text[pos - 1] != '[' && text[pos - 1] != ',' ) {
			continue;
		}
		if ( c == '"' ) {
			end = pos + 1;
			while ( end < len && text[end] != '"' ) {
				if ( text[end] == '\\' ) {
					end++;
				}
				end++;
			}
			end++;
		} else if ( ( c >= '0' && c <= '9' ) || c == '-' || c == 't' || c == 'f' || c == 'n' ) {
			end = pos;
			while ( end < len && text[end] != ',' && text[end] != '}' && text[end] != ']' ) {
				end++;
			}
		} else {
			continue;
		}
		for ( h = 0; h < hostileCount; h++ ) {
			char	*mutated = (char *)malloc( (size_t)len + 64 );

			memcpy( mutated, text, (size_t)start );
			strcpy( mutated + start, hostile[h] );
			strcat( mutated, text + end );
			Answer( 200, mutated );
			CheckOutcome( fx, hostile[h] );
			free( mutated );
		}
	}
}


static void TestHostile( void ) {
	const fixture_t	*fx;
	int				i;

	StartSession();
	for ( fx = fixtures; fx->name != NULL; fx++ ) {
		int len = (int)strlen( fx->body );

		// the document cut off at every position (a truncated answer is never valid)
		for ( i = 0; i < len; i++ ) {
			char cut[2048];

			memcpy( cut, fx->body, (size_t)i );
			cut[i] = '\0';
			Answer( 200, cut );
			tests_run++;
			if ( fx->run() == RS_ERR_NONE ) {
				tests_failed++;
				printf( "FAIL %s: a document cut at %d of %d bytes is accepted\n", fx->name, i, len );
			}
		}
		// the whole answer is something else
		Answer( 200, "" );
		CheckOutcome( fx, "empty" );
		Answer( 200, "null" );
		CheckOutcome( fx, "null" );
		Answer( 200, "[]" );
		CheckOutcome( fx, "array" );
		Answer( 200, "123" );
		CheckOutcome( fx, "number" );
		Answer( 200, "\"text\"" );
		CheckOutcome( fx, "string" );
		Answer( 200, "<html><body>502</body></html>" );
		CheckOutcome( fx, "html" );
		Answer( 200, "{\"error\":{\"code\":\"internal\",\"text\":\"x\"}}" );
		CheckOutcome( fx, "an error document with status 200" );

		// one byte of the answer replaced by hostile bytes, 300 times
		for ( i = 0; i < 300; i++ ) {
			char	flipped[2048];
			int		at = (int)( FuzzNext() % (unsigned int)len );
			static const unsigned char	bytes[] = { 0x00, 0x01, 0x22, 0x2c, 0x3a, 0x5b, 0x5d, 0x7b, 0x7d, 0x80, 0xc0, 0xe2, 0xf0, 0xff, 0x5c };

			memcpy( flipped, fx->body, (size_t)len + 1 );
			flipped[at] = (char)bytes[FuzzNext() % sizeof( bytes )];
			Answer( 200, flipped );
			CheckOutcome( fx, "flip" );
		}

		MutateLeaves( fx );
	}
}


static void TestHostileShapes( void ) {
	rs_ranklist_s	list;
	rs_serverlist_t	*servers = &run_servers;
	rs_rankties_t	ties;
	rs_userinfo_t	info;
	rs_err_t		err;
	char			*big;
	int				i;

	StartSession();

	// invalid UTF-8 and an embedded NUL in a name
	Answer( 200, "{\"found\":true,\"visname\":\"a\xff" "b\xc3(c\xe2\x82\",\"country\":\"D\\u0000E\",\"total\":1}" );
	CHECK( RS_HttpDataUserInfo( 42, &info, &err ) );
	CHECK_STR( info.visname, "a?b?(c??" );
	CHECK_STR( info.country, "D" );
	// an emoji (a surrogate pair) becomes one '?', a lone surrogate is a broken document
	Answer( 200, "{\"found\":true,\"visname\":\"\\ud83d\\ude00x\",\"country\":\"\",\"total\":1}" );
	CHECK( RS_HttpDataUserInfo( 42, &info, &err ) );
	CHECK_STR( info.visname, "?x" );
	Answer( 200, "{\"found\":true,\"visname\":\"\\ud800y\",\"country\":\"\",\"total\":1}" );
	CHECK( !RS_HttpDataUserInfo( 42, &info, &err ) );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
	// a name of 100000 characters in a 64 KiB answer: cut at the buffer
	big = (char *)malloc( 70000 );
	strcpy( big, "{\"found\":true,\"visname\":\"" );
	i = (int)strlen( big );
	memset( big + i, 'n', 60000 );
	big[i + 60000] = '\0';
	strcat( big, "\",\"country\":\"DE\",\"total\":1}" );
	Answer( 200, big );
	CHECK( RS_HttpDataUserInfo( 42, &info, &err ) );
	CHECK_INT( (int)strlen( info.visname ), RS_VISNAME_LEN - 1 );
	free( big );

	// 200 servers where 128 is the bound; 65 ties where 64 is the bound
	big = (char *)malloc( 70000 );
	strcpy( big, "{\"servers\":[" );
	for ( i = 0; i < RS_DATA_SERVERS_MAX + 1; i++ ) {
		strcat( big, i ? "," : "" );
		strcat( big, "{\"server_id\":1,\"name\":\"n\",\"map\":\"m\",\"address\":\"a\",\"players\":1}" );
	}
	strcat( big, "]}" );
	Answer( 200, big );
	CHECK( !RS_HttpDataServerList( servers, &err ) );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
	CHECK_INT( servers->count, 0 );
	// exactly the bound is fine
	strcpy( big, "{\"servers\":[" );
	for ( i = 0; i < RS_DATA_SERVERS_MAX; i++ ) {
		strcat( big, i ? "," : "" );
		strcat( big, "{\"server_id\":1,\"name\":\"n\",\"map\":\"m\",\"address\":\"a\",\"players\":1}" );
	}
	strcat( big, "]}" );
	Answer( 200, big );
	CHECK( RS_HttpDataServerList( servers, &err ) );
	CHECK_INT( servers->count, RS_DATA_SERVERS_MAX );
	strcpy( big, "{\"visnames\":[" );
	for ( i = 0; i < RS_DATA_TIE_MAX + 1; i++ ) {
		strcat( big, i ? ",\"a\"" : "\"a\"" );
	}
	strcat( big, "]}" );
	Answer( 200, big );
	CHECK( !RS_HttpDataRankTies( "st1", 1, -1, 1000, &ties, &err ) );
	CHECK_INT( ties.count, 0 );
	free( big );

	// nesting: 5000 levels would blow the stack of a recursive parser
	big = (char *)malloc( 20000 );
	memset( big, '[', 5000 );
	big[5000] = '\0';
	Answer( 200, big );
	CHECK( !RS_HttpDataTopList( "st1", 1, -1, 0, 0, 10, &list, &err ) );
	CHECK_INT( err.code, RS_ERR_INTERNAL );
	strcpy( big, "{\"rows\":" );
	for ( i = 0; i < 3000; i++ ) {
		strcat( big, "[" );
	}
	Answer( 200, big );
	CHECK( !RS_HttpDataTopList( "st1", 1, -1, 0, 0, 10, &list, &err ) );
	free( big );
	// a document of a thousand keys with the wanted one at the end
	big = (char *)malloc( 40000 );
	strcpy( big, "{" );
	for ( i = 0; i < 1500; i++ ) {
		char key[40];

		snprintf( key, sizeof( key ), "\"junk%d\":%d,", i, i );
		strcat( big, key );
	}
	strcat( big, "\"rank\":6}" );
	Answer( 200, big );
	{
		int rank = 0;

		CHECK( RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		CHECK_INT( rank, 6 );
	}
	free( big );

	// a number that does not fit: huge, negative, fraction, exponent
	{
		int rank = 7;

		Answer( 200, "{\"rank\":1e400}" );
		CHECK( !RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		Answer( 200, "{\"rank\":99999999999999999999}" );
		CHECK( !RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		Answer( 200, "{\"rank\":-5}" );
		CHECK( !RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		Answer( 200, "{\"rank\":2.5}" );
		CHECK( !RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		Answer( 200, "{\"rank\":\"3\"}" );
		CHECK( !RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		Answer( 200, "{\"rank\":2147483647}" );
		CHECK( RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		CHECK_INT( rank, 2147483647 );
		Answer( 200, "{\"rank\":3.0}" );
		CHECK( RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		CHECK_INT( rank, 3 );
		// unknown fields are ignored
		Answer( 200, "{\"rank\":4,\"extra\":{\"deep\":[1,2]},\"new_field\":true}" );
		CHECK( RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		CHECK_INT( rank, 4 );
		// the same key twice: cJSON takes the first, still a number
		Answer( 200, "{\"rank\":5,\"rank\":\"x\"}" );
		CHECK( RS_HttpDataRankOfTime( "st1", 1, -1, 1, &rank, &err ) );
		CHECK_INT( rank, 5 );
	}
}


int main( void ) {
	const char	*base = getenv( "TMPDIR" );
	char		dir[256];

	snprintf( dir, sizeof( dir ), "%s/rs_data_http_test_XXXXXX", base != NULL && base[0] != '\0' ? base : "/tmp" );
	if ( mkdtemp( dir ) == NULL ) {
		printf( "cannot make a temporary directory\n" );
		return 1;
	}
	snprintf( key_path, sizeof( key_path ), "%s/rs_server.key", dir );

	TestHappy();
	TestParsedValues();
	TestSubmit();
	TestErrors();
	TestHostile();
	TestHostileShapes();
	RS_HttpShutdown();

	unlink( key_path );
	rmdir( dir );
	printf( "http data unit test: %d checks, %d failed\n", tests_run, tests_failed );
	return tests_failed != 0;
}
