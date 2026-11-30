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
// rs_data_http.c -- the HTTP backend of rs_data.h: every function is one call of
// the in-game API of q3df.org (public OpenAPI contract of the in-game API)
//
// Rules:
//  * The request is built with cJSON, the text of the game is converted from
//    Latin1 to UTF-8 on the way out and back on the way in (rs_utf8.h).  The
//    commands never see JSON, curl or UTF-8.
//  * The answer of the API server is data, not trusted: it is parsed with cJSON
//    after a depth check, every field is read through a typed getter that checks
//    the type, the integer range and the string size, arrays have the bound of
//    the game's fixed arrays, and anything else is RS_ERR_INTERNAL ("malformed
//    answer").  Unknown fields are ignored (the API server may add fields).
//  * Transport, token and error mapping are rs_http.c (RS_HttpCall).

#include "rs_local.h"
#include "rs_data.h"
#include "rs_data_backend.h"
#include "rs_http.h"
#include "rs_utf8.h"

#include "../libcjson/cJSON.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

#define RS_JSON_MAX_DEPTH		12
// the longest request text (the userinfo of a record, MAX_INFO_STRING - 1 characters) as UTF-8: two bytes per character
#define RS_HTTP_TEXT_BUF		( MAX_INFO_STRING * 2 + 1 )
// startat of the API (RS_CMDLIB_MAX_PAGE)
#define RS_HTTP_STARTAT_MAX		3000
#define RS_HTTP_TERM_CHARS		79
// the key of the field that made the last answer fail, for the log line
static RS_THREAD_LOCAL const char	*rs_json_bad_key;


/* ---- request building ----------------------------------------------------------- */

static cJSON *RS_ReqNew( void ) {
	return cJSON_CreateObject();
}


static void RS_ReqInt( cJSON *req, const char *key, int value ) {
	cJSON_AddNumberToObject( req, key, value );
}


static void RS_ReqBool( cJSON *req, const char *key, qboolean value ) {
	cJSON_AddBoolToObject( req, key, value ? 1 : 0 );
}


// text of the game: UTF-8 on the wire, at most maxChars characters
static void RS_ReqStr( cJSON *req, const char *key, const char *latin1, int maxChars ) {
	char	utf8[RS_HTTP_TEXT_BUF];

	RS_Latin1ToUtf8( latin1 != NULL ? latin1 : "", maxChars, utf8, sizeof( utf8 ) );
	cJSON_AddStringToObject( req, key, utf8 );
}


static int RS_StartAt( int startat ) {
	return startat < 0 ? 0 : ( startat > RS_HTTP_STARTAT_MAX ? RS_HTTP_STARTAT_MAX : startat );
}


static int RS_Limit( int limit, int max ) {
	return limit > max ? max : limit;
}


/* ---- answer parsing --------------------------------------------------------------- */

// the nesting of the text, without parsing it: a hostile answer must not make
// the recursive parser of cJSON run deep
static qboolean RS_JsonDepthOk( const char *text, int maxDepth ) {
	int			depth = 0;
	qboolean	inString = qfalse;

	for ( ; *text != '\0'; text++ ) {
		char c = *text;

		if ( inString ) {
			if ( c == '\\' && text[1] != '\0' ) {
				text++;
			} else if ( c == '"' ) {
				inString = qfalse;
			}
			continue;
		}
		if ( c == '"' ) {
			inString = qtrue;
		} else if ( c == '[' || c == '{' ) {
			if ( ++depth > maxDepth ) {
				return qfalse;
			}
		} else if ( c == ']' || c == '}' ) {
			depth--;
		}
	}
	return qtrue;
}


static qboolean RS_JsonBad( const char *key ) {
	rs_json_bad_key = key;
	return qfalse;
}


static qboolean J_Int( const cJSON *obj, const char *key, double min, double max, int *out ) {
	const cJSON *item = cJSON_GetObjectItemCaseSensitive( (cJSON *)obj, key );

	// a NaN or an infinity fails every comparison; a fraction is not an integer
	if ( !cJSON_IsNumber( item ) || !( item->valuedouble >= min && item->valuedouble <= max ) ||
		item->valuedouble != (double)(long long)item->valuedouble ) {
		return RS_JsonBad( key );
	}
	*out = (int)item->valuedouble;
	return qtrue;
}


static qboolean J_UInt( const cJSON *obj, const char *key, unsigned int *out ) {
	const cJSON *item = cJSON_GetObjectItemCaseSensitive( (cJSON *)obj, key );

	if ( !cJSON_IsNumber( item ) || !( item->valuedouble >= 0.0 && item->valuedouble <= 4294967295.0 ) ||
		item->valuedouble != (double)(long long)item->valuedouble ) {
		return RS_JsonBad( key );
	}
	*out = (unsigned int)(long long)item->valuedouble;
	return qtrue;
}


static qboolean J_Double( const cJSON *obj, const char *key, double min, double max, double *out ) {
	const cJSON *item = cJSON_GetObjectItemCaseSensitive( (cJSON *)obj, key );

	if ( !cJSON_IsNumber( item ) || !( item->valuedouble >= min && item->valuedouble <= max ) ) {
		return RS_JsonBad( key );
	}
	*out = item->valuedouble;
	return qtrue;
}


static qboolean J_Bool( const cJSON *obj, const char *key, qboolean *out ) {
	const cJSON *item = cJSON_GetObjectItemCaseSensitive( (cJSON *)obj, key );

	if ( !cJSON_IsBool( item ) ) {
		return RS_JsonBad( key );
	}
	*out = cJSON_IsTrue( item ) ? qtrue : qfalse;
	return qtrue;
}


// a string, converted to the Latin1 of the game and cut at the buffer
static qboolean J_Str( const cJSON *obj, const char *key, char *out, int size ) {
	const cJSON *item = cJSON_GetObjectItemCaseSensitive( (cJSON *)obj, key );

	if ( !cJSON_IsString( item ) || item->valuestring == NULL ) {
		return RS_JsonBad( key );
	}
	RS_Utf8ToLatin1( item->valuestring, out, size );
	return qtrue;
}


// an array of at most max items: *count is its size
static const cJSON *J_Array( const cJSON *obj, const char *key, int max, int *count ) {
	const cJSON *item = cJSON_GetObjectItemCaseSensitive( (cJSON *)obj, key );
	int			size;

	if ( !cJSON_IsArray( item ) ) {
		RS_JsonBad( key );
		return NULL;
	}
	size = cJSON_GetArraySize( item );
	if ( size > max ) {
		RS_JsonBad( key );
		return NULL;
	}
	*count = size;
	return item;
}


static qboolean J_IsObject( const cJSON *item ) {
	return cJSON_IsObject( item ) ? qtrue : RS_JsonBad( "(row)" );
}


// the malformed answer: log text for the server log, never shown to a player
static qboolean RS_HttpBad( cJSON *root, rs_err_t *err, const char *endpoint ) {
	char text[200];

	Com_sprintf( text, sizeof( text ), "malformed answer of %s (field '%s')", endpoint,
		rs_json_bad_key != NULL ? rs_json_bad_key : "?" );
	RS_ErrSet( err, RS_ERR_INTERNAL, text );
	cJSON_Delete( root );
	return qfalse;
}


/*
===============
RS_HttpRun

One call: the request (consumed) is printed, sent and the answer parsed.  NULL
means err is set.  The root of the answer has to be an object.
===============
*/
static cJSON *RS_HttpRun( const char *method, const char *endpoint, cJSON *request, qboolean isSubmit, rs_err_t *err ) {
	char	*body = NULL;
	char	*answer = NULL;
	cJSON	*root;

	RS_ErrClear( err );
	rs_json_bad_key = NULL;
	if ( request != NULL ) {
		body = cJSON_PrintUnformatted( request );
		cJSON_Delete( request );
		if ( body == NULL ) {
			RS_ErrSet( err, RS_ERR_INTERNAL, "cannot build the request" );
			return NULL;
		}
	}
	if ( !RS_HttpCall( method, endpoint, body, isSubmit, &answer, err ) ) {
		free( body );
		return NULL;
	}
	free( body );

	if ( !RS_JsonDepthOk( answer, RS_JSON_MAX_DEPTH ) ) {
		free( answer );
		RS_ErrSet( err, RS_ERR_INTERNAL, "the answer nests too deep" );
		return NULL;
	}
	root = cJSON_ParseWithLength( answer, strlen( answer ) );
	free( answer );
	if ( root == NULL || !cJSON_IsObject( root ) ) {
		cJSON_Delete( root );
		RS_ErrSet( err, RS_ERR_INTERNAL, "the answer is not a JSON object" );
		return NULL;
	}
	return root;
}


static qboolean RS_HttpOk( cJSON *root, rs_err_t *err, const char *endpoint ) {
	qboolean ok = qfalse;

	if ( J_Bool( root, "ok", &ok ) && ok ) {
		cJSON_Delete( root );
		return qtrue;
	}
	return RS_HttpBad( root, err, endpoint );
}


static qboolean RS_BadRequest( rs_err_t *err, const char *text ) {
	RS_ErrSet( err, RS_ERR_BAD_REQUEST, text );
	return qfalse;
}


/* ---- device login ---------------------------------------------------------------- */

qboolean RS_HttpDataLoginStart( const rs_login_start_req_t *req, rs_login_start_res_t *res, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body = RS_ReqNew();
	int			id;
	char		code[RS_LOGIN_CODE_LEN + 8];
	int			i;

	memset( res, 0, sizeof( *res ) );
	RS_ReqStr( body, "name", req->name, RS_LOGIN_PLAYER_NAME_LEN );
	RS_ReqStr( body, "ip", req->ip, 63 );
	RS_ReqInt( body, "client_num", req->client_num < 0 ? 0 : ( req->client_num > 63 ? 63 : req->client_num ) );
	RS_ReqBool( body, "cleanup", req->cleanup );
	root = RS_HttpRun( "POST", "/login/start", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !J_Int( root, "id", 1, INT_MAX, &id ) || !J_Str( root, "code", code, sizeof( code ) ) ||
		(int)strlen( code ) != RS_LOGIN_CODE_LEN ) {
		return RS_HttpBad( root, err, "/login/start" );
	}
	// the alphabet of the code: nothing else is shown to a player
	for ( i = 0; i < RS_LOGIN_CODE_LEN; i++ ) {
		if ( code[i] == '\0' || strchr( RS_LOGIN_ALPHABET, code[i] ) == NULL ) {
			rs_json_bad_key = "code";
			return RS_HttpBad( root, err, "/login/start" );
		}
	}
	res->id = id;
	Q_strncpyz( res->code, code, sizeof( res->code ) );
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataLoginCancel( int serverId, int id, rs_err_t *err ) {
	cJSON	*body = RS_ReqNew();
	cJSON	*root;

	( void )serverId;
	if ( id < 1 ) {
		cJSON_Delete( body );
		return RS_BadRequest( err, "no login code to cancel" );
	}
	RS_ReqInt( body, "id", id );
	root = RS_HttpRun( "POST", "/login/cancel", body, qfalse, err );
	return root != NULL && RS_HttpOk( root, err, "/login/cancel" );
}


qboolean RS_HttpDataLoginPoll( int serverId, const int *ids, int count,
	rs_login_poll_row_t *rows, int *rowCount, int rowsMax, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	cJSON		*array;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			i;

	( void )serverId;
	*rowCount = 0;
	RS_ErrClear( err );
	if ( count <= 0 ) {
		return qtrue;
	}
	if ( count > RS_LOGIN_POLL_MAX ) {
		return RS_BadRequest( err, "too many login codes in one poll" );
	}

	body = RS_ReqNew();
	array = cJSON_AddArrayToObject( body, "ids" );
	for ( i = 0; i < count; i++ ) {
		if ( ids[i] < 1 ) {
			cJSON_Delete( body );
			return RS_BadRequest( err, "bad login code id" );
		}
		cJSON_AddItemToArray( array, cJSON_CreateNumber( ids[i] ) );
	}
	root = RS_HttpRun( "POST", "/login/poll", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", RS_LOGIN_POLL_MAX, &size );
	if ( list == NULL || size > rowsMax ) {
		return RS_HttpBad( root, err, "/login/poll" );
	}
	i = 0;
	cJSON_ArrayForEach( item, list ) {
		rs_login_poll_row_t	*row = &rows[i];
		char				kind[16];
		int					j;
		qboolean			asked = qfalse;

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Int( item, "id", 1, INT_MAX, &row->id ) || !J_Str( item, "kind", kind, sizeof( kind ) ) ) {
			return RS_HttpBad( root, err, "/login/poll" );
		}
		// only ids that were asked for, each at most once: a foreign or repeated
		// row could confirm somebody else's login
		for ( j = 0; j < count; j++ ) {
			asked = ( asked || ids[j] == row->id ) ? qtrue : qfalse;
		}
		for ( j = 0; j < i; j++ ) {
			if ( rows[j].id == row->id ) {
				asked = qfalse;
			}
		}
		if ( !asked ) {
			rs_json_bad_key = "id";
			return RS_HttpBad( root, err, "/login/poll" );
		}
		if ( !strcmp( kind, "applied" ) ) {
			row->kind = RS_LOGIN_POLL_APPLIED;
			if ( !J_Int( item, "userid", 1, INT_MAX, &row->userid ) || !J_Str( item, "visname", row->visname, sizeof( row->visname ) ) ) {
				return RS_HttpBad( root, err, "/login/poll" );
			}
		} else if ( !strcmp( kind, "denied" ) ) {
			row->kind = RS_LOGIN_POLL_DENIED;
		} else if ( !strcmp( kind, "expired" ) ) {
			row->kind = RS_LOGIN_POLL_EXPIRED;
		} else if ( !strcmp( kind, "failed" ) ) {
			row->kind = RS_LOGIN_POLL_FAILED;
		} else {
			rs_json_bad_key = "kind";
			return RS_HttpBad( root, err, "/login/poll" );
		}
		i++;
	}
	*rowCount = i;
	cJSON_Delete( root );
	return qtrue;
}


// the API server has no password endpoint on purpose: the key of the player stays on his machine
qboolean RS_HttpDataLoginPassword( const char *username, const char *password, int serverId,
	rs_login_password_res_t *res, rs_err_t *err ) {
	( void )username;
	( void )password;
	( void )serverId;
	memset( res, 0, sizeof( *res ) );
	RS_ErrSet( err, RS_ERR_UNCONFIGURED, "the http backend has no password login" );
	return qfalse;
}


qboolean RS_HttpDataUserTouchLogin( int serverId, int userid, rs_err_t *err ) {
	cJSON	*body = RS_ReqNew();
	cJSON	*root;

	( void )serverId;
	if ( userid < 1 ) {
		cJSON_Delete( body );
		return RS_BadRequest( err, "no user" );
	}
	RS_ReqInt( body, "user_id", userid );
	root = RS_HttpRun( "POST", "/user/touch-login", body, qfalse, err );
	return root != NULL && RS_HttpOk( root, err, "/user/touch-login" );
}


qboolean RS_HttpDataUserLogout( int userid, rs_err_t *err ) {
	cJSON	*body = RS_ReqNew();
	cJSON	*root;

	if ( userid < 1 ) {
		cJSON_Delete( body );
		return RS_BadRequest( err, "no user" );
	}
	RS_ReqInt( body, "user_id", userid );
	root = RS_HttpRun( "POST", "/user/logout", body, qfalse, err );
	return root != NULL && RS_HttpOk( root, err, "/user/logout" );
}


/* ---- users ------------------------------------------------------------------------ */

qboolean RS_HttpDataUserFind( const char *nameOrId, qboolean byId, rs_userlookup_s *out, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;

	memset( out, 0, sizeof( *out ) );
	RS_ErrClear( err );
	if ( nameOrId == NULL || nameOrId[0] == '\0' ) {
		return qtrue;	// the API wants a query; nobody matches nothing
	}
	body = RS_ReqNew();
	RS_ReqStr( body, "query", nameOrId, RS_HTTP_TERM_CHARS );
	RS_ReqBool( body, "by_id", byId );
	root = RS_HttpRun( "POST", "/user/find", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "matches", RS_DATA_USER_MATCHES, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/user/find" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_usermatch_t *match = &out->match[out->count];

		if ( !J_IsObject( item ) || !J_Int( item, "id", 1, INT_MAX, &match->id ) ||
			!J_Str( item, "visname", match->visname, sizeof( match->visname ) ) ||
			!J_Str( item, "strip_visname", match->strip_visname, sizeof( match->strip_visname ) ) ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/user/find" );
		}
		out->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataUserInfo( int userid, rs_userinfo_t *out, rs_err_t *err ) {
	cJSON	*root;
	cJSON	*body = RS_ReqNew();

	memset( out, 0, sizeof( *out ) );
	if ( userid < 1 ) {
		cJSON_Delete( body );
		RS_ErrClear( err );
		return qtrue;
	}
	RS_ReqInt( body, "user_id", userid );
	root = RS_HttpRun( "POST", "/user/info", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !J_Bool( root, "found", &out->found ) || !J_Str( root, "visname", out->visname, sizeof( out->visname ) ) ||
		!J_Str( root, "country", out->country, sizeof( out->country ) ) || !J_Int( root, "total", 0, INT_MAX, &out->total ) ) {
		memset( out, 0, sizeof( *out ) );
		return RS_HttpBad( root, err, "/user/info" );
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataUserStats( int userid, rs_userstat_t *stats, int *count, int statsMax, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body = RS_ReqNew();
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( statsMax, RS_DATA_USER_STATS_MAX );

	*count = 0;
	if ( userid < 1 || max < 1 ) {
		cJSON_Delete( body );
		RS_ErrClear( err );
		return qtrue;
	}
	RS_ReqInt( body, "user_id", userid );
	root = RS_HttpRun( "POST", "/user/stats", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "stats", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/user/stats" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_userstat_t *stat = &stats[*count];

		memset( stat, 0, sizeof( *stat ) );
		if ( !J_IsObject( item ) || !J_Int( item, "physic", 0, 1, &stat->physic ) || !J_Int( item, "mode", -1, 7, &stat->mode ) ||
			!J_Int( item, "count", 0, INT_MAX, &stat->count ) || !J_Int( item, "records", 0, INT_MAX, &stat->records ) ||
			!J_Int( item, "top3", 0, INT_MAX, &stat->top3 ) || !J_Int( item, "top5", 0, INT_MAX, &stat->top5 ) ||
			!J_Double( item, "averank", 0.0, 1.0e9, &stat->averank ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/user/stats" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


static const char *RS_UserListKind( rs_userlist_t kind ) {
	switch ( kind ) {
		case RS_USER_LIST_RECENT:			return "recent";
		case RS_USER_LIST_BEST:				return "best";
		case RS_USER_LIST_WORST:			return "worst";
		case RS_USER_LIST_BESTRANK:			return "bestrank";
		case RS_USER_LIST_WORSTRANK:		return "worstrank";
		case RS_USER_LIST_MOSTPLAYED:		return "mostplayed";
		case RS_USER_LIST_LEASTPLAYED:		return "leastplayed";
		case RS_USER_LIST_MOSTIMPROVED:		return "mostimproved";
		case RS_USER_LIST_LEASTIMPROVED:	return "leastimproved";
		default:							return NULL;
	}
}


// a ruleset the API takes: physic 0/1 and mode -1..7
static qboolean RS_RulesetOk( int physic, int mode ) {
	return ( physic == 0 || physic == 1 ) && mode >= -1 && mode <= 7;
}


qboolean RS_HttpDataUserMapList( int userid, int physic, int mode, rs_userlist_t kind, int startat,
	rs_usermaprow_t *rows, int *count, int limit, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	const char	*kindText = RS_UserListKind( kind );
	int			size;
	int			max = RS_Limit( limit, RS_DATA_PAGE_MAX );

	*count = 0;
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	if ( userid < 1 || kindText == NULL || !RS_RulesetOk( physic, mode ) ) {
		return RS_BadRequest( err, "bad map list request" );
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "user_id", userid );
	RS_ReqInt( body, "physic", physic );
	RS_ReqInt( body, "mode", mode );
	cJSON_AddStringToObject( body, "kind", kindText );
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/user/maplist", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/user/maplist" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_usermaprow_t *row = &rows[*count];

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Str( item, "map", row->map, sizeof( row->map ) ) ||
			!J_Int( item, "mstime", 0, INT_MAX, &row->mstime ) || !J_Int( item, "ts", 0, INT_MAX, &row->ts ) ||
			!J_Int( item, "dfrank", 1, INT_MAX, &row->dfrank ) || !J_Int( item, "dfcnt", 0, INT_MAX, &row->dfcnt ) ||
			!J_Int( item, "extra", INT_MIN, INT_MAX, &row->extra ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/user/maplist" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataUserBeaten( int userid, int physic, int mode, qboolean tied, int startat,
	rs_userbeatenrow_t *rows, int *count, int limit, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( limit, RS_DATA_PAGE_MAX );

	*count = 0;
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	if ( userid < 1 || !RS_RulesetOk( physic, mode ) ) {
		return RS_BadRequest( err, "bad beaten request" );
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "user_id", userid );
	RS_ReqInt( body, "physic", physic );
	RS_ReqInt( body, "mode", mode );
	RS_ReqBool( body, "tied", tied );
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/user/beaten", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/user/beaten" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_userbeatenrow_t *row = &rows[*count];

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Str( item, "map", row->map, sizeof( row->map ) ) ||
			!J_Int( item, "mstime", 0, INT_MAX, &row->mstime ) || !J_Int( item, "ts", 0, INT_MAX, &row->ts ) ||
			!J_Str( item, "visname", row->visname, sizeof( row->visname ) ) ||
			!J_Str( item, "strip_visname", row->strip_visname, sizeof( row->strip_visname ) ) ||
			!J_Int( item, "dfrank", 1, INT_MAX, &row->dfrank ) || !J_Int( item, "dfcnt", 0, INT_MAX, &row->dfcnt ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/user/beaten" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataUserHistory( int userid, const char *map, int physic, int mode, int startat,
	int limit, rs_userhistory_t *out, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( limit, RS_DATA_PAGE_MAX );

	memset( out, 0, sizeof( *out ) );
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	if ( userid < 1 || map == NULL || map[0] == '\0' || !RS_RulesetOk( physic, mode ) ) {
		return RS_BadRequest( err, "bad history request" );
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "user_id", userid );
	RS_ReqStr( body, "map", map, RS_DATA_MAP_LEN - 1 );
	RS_ReqInt( body, "physic", physic );
	RS_ReqInt( body, "mode", mode );
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/user/history", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL || !J_Int( root, "count_now", 0, INT_MAX, &out->countNow ) ) {
		memset( out, 0, sizeof( *out ) );
		return RS_HttpBad( root, err, "/user/history" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_userhistoryrow_t *row = &out->row[out->count];

		if ( !J_IsObject( item ) || !J_Int( item, "mstime", 0, INT_MAX, &row->mstime ) || !J_Int( item, "ts", 0, INT_MAX, &row->ts ) ||
			!J_Int( item, "dfrank", 1, INT_MAX, &row->dfrank ) || !J_Int( item, "dfcnt", 1, INT_MAX, &row->dfcnt ) ||
			!J_Int( item, "dfranknow", 1, INT_MAX, &row->dfranknow ) ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/user/history" );
		}
		out->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataUserAliases( int userid, int startat, rs_useralias_t *rows, int *count, int limit, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( limit, RS_DATA_PAGE_MAX );

	*count = 0;
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	if ( userid < 1 ) {
		return RS_BadRequest( err, "no user" );
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "user_id", userid );
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/user/aliases", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/user/aliases" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_useralias_t *row = &rows[*count];

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Str( item, "nickname", row->nickname, sizeof( row->nickname ) ) ||
			!J_Int( item, "count", 1, INT_MAX, &row->count ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/user/aliases" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


/* ---- admin ------------------------------------------------------------------------- */

qboolean RS_HttpDataAdminBits( int userid, int serverId, unsigned int *bits, rs_err_t *err ) {
	cJSON	*root;
	cJSON	*body = RS_ReqNew();

	( void )serverId;
	*bits = 0;
	if ( userid < 1 ) {
		cJSON_Delete( body );
		RS_ErrClear( err );
		return qtrue;
	}
	RS_ReqInt( body, "user_id", userid );
	root = RS_HttpRun( "POST", "/admin/bits", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !J_UInt( root, "bits", bits ) ) {
		*bits = 0;
		return RS_HttpBad( root, err, "/admin/bits" );
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataAdminLog( int userid, int serverId, int accessId, const char *parameter, rs_err_t *err ) {
	cJSON	*root;
	cJSON	*body;

	( void )serverId;
	if ( userid < 1 || accessId < 0 ) {
		return RS_BadRequest( err, "bad admin log line" );
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "user_id", userid );
	RS_ReqInt( body, "access_id", accessId );
	RS_ReqStr( body, "parameter", parameter, 320 );
	// not idempotent: the answer is the only retry guard, the caller does not retry
	root = RS_HttpRun( "POST", "/admin/log", body, qfalse, err );
	return root != NULL && RS_HttpOk( root, err, "/admin/log" );
}


/* ---- ranks ------------------------------------------------------------------------- */

static qboolean RS_ParseRankPos( cJSON *root, rs_rankpos_s *pos, rs_err_t *err, const char *endpoint ) {
	if ( !J_Bool( root, "found", &pos->found ) || !J_Int( root, "mstime", 0, INT_MAX, &pos->mstime ) ||
		!J_Int( root, "dfrank", 0, INT_MAX, &pos->dfrank ) || !J_Int( root, "count", 0, INT_MAX, &pos->count ) ||
		!J_Int( root, "record", 0, INT_MAX, &pos->record ) || !J_Int( root, "timestamp", 0, INT_MAX, &pos->timestamp ) ) {
		memset( pos, 0, sizeof( *pos ) );
		return RS_HttpBad( root, err, endpoint );
	}
	cJSON_Delete( root );
	return qtrue;
}


// the fields every ruleset request carries; the map is the way the game passes it
static cJSON *RS_RulesetRequest( const char *map, int physic, int mode ) {
	cJSON *body = RS_ReqNew();

	RS_ReqStr( body, "map", map, RS_DATA_MAP_LEN - 1 );
	RS_ReqInt( body, "physic", physic );
	RS_ReqInt( body, "mode", mode );
	return body;
}


static qboolean RS_RulesetRequestOk( const char *map, int physic, int mode, rs_err_t *err ) {
	RS_ErrClear( err );
	if ( map == NULL || map[0] == '\0' || !RS_RulesetOk( physic, mode ) ) {
		return RS_BadRequest( err, "bad ruleset" );
	}
	return qtrue;
}


qboolean RS_HttpDataTimeOf( int userid, const char *map, int physic, int mode, rs_rankpos_s *pos, rs_err_t *err ) {
	cJSON	*root;
	cJSON	*body;

	memset( pos, 0, sizeof( *pos ) );
	if ( userid < 1 ) {
		RS_ErrClear( err );
		return qtrue;	// a player that is not logged in has no time
	}
	if ( !RS_RulesetRequestOk( map, physic, mode, err ) ) {
		return qfalse;
	}
	body = RS_RulesetRequest( map, physic, mode );
	RS_ReqInt( body, "user_id", userid );
	root = RS_HttpRun( "POST", "/time", body, qfalse, err );
	return root != NULL && RS_ParseRankPos( root, pos, err, "/time" );
}


qboolean RS_HttpDataRankStats( const char *map, int physic, int mode, int *count, int *record, rs_err_t *err ) {
	cJSON	*root;

	*count = 0;
	*record = 0;
	if ( !RS_RulesetRequestOk( map, physic, mode, err ) ) {
		return qfalse;
	}
	root = RS_HttpRun( "POST", "/rank/stats", RS_RulesetRequest( map, physic, mode ), qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !J_Int( root, "count", 0, INT_MAX, count ) || !J_Int( root, "record", 0, INT_MAX, record ) ) {
		*count = 0;
		*record = 0;
		return RS_HttpBad( root, err, "/rank/stats" );
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataRankOfTime( const char *map, int physic, int mode, int mstime, int *rank, rs_err_t *err ) {
	cJSON	*root;
	cJSON	*body;

	*rank = 0;
	if ( !RS_RulesetRequestOk( map, physic, mode, err ) ) {
		return qfalse;
	}
	if ( mstime < 0 ) {
		return RS_BadRequest( err, "negative time" );
	}
	body = RS_RulesetRequest( map, physic, mode );
	RS_ReqInt( body, "mstime", mstime );
	root = RS_HttpRun( "POST", "/rank/of-time", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !J_Int( root, "rank", 1, INT_MAX, rank ) ) {
		*rank = 0;
		return RS_HttpBad( root, err, "/rank/of-time" );
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataRankAt( const char *map, int physic, int mode, int rank, rs_rankpos_s *pos, rs_err_t *err ) {
	cJSON	*root;
	cJSON	*body;

	memset( pos, 0, sizeof( *pos ) );
	if ( !RS_RulesetRequestOk( map, physic, mode, err ) ) {
		return qfalse;
	}
	body = RS_RulesetRequest( map, physic, mode );
	RS_ReqInt( body, "rank", rank < 1 ? 1 : rank );
	root = RS_HttpRun( "POST", "/rank/at", body, qfalse, err );
	return root != NULL && RS_ParseRankPos( root, pos, err, "/rank/at" );
}


qboolean RS_HttpDataRankTies( const char *map, int physic, int mode, int mstime, rs_rankties_t *out, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;

	memset( out, 0, sizeof( *out ) );
	if ( !RS_RulesetRequestOk( map, physic, mode, err ) ) {
		return qfalse;
	}
	if ( mstime < 0 ) {
		return RS_BadRequest( err, "negative time" );
	}
	body = RS_RulesetRequest( map, physic, mode );
	RS_ReqInt( body, "mstime", mstime );
	root = RS_HttpRun( "POST", "/rank/ties", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "visnames", RS_DATA_TIE_MAX, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/rank/ties" );
	}
	cJSON_ArrayForEach( item, list ) {
		if ( !cJSON_IsString( item ) || item->valuestring == NULL ) {
			memset( out, 0, sizeof( *out ) );
			rs_json_bad_key = "visnames";
			return RS_HttpBad( root, err, "/rank/ties" );
		}
		RS_Utf8ToLatin1( item->valuestring, out->visname[out->count], sizeof( out->visname[0] ) );
		out->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


static qboolean RS_ParseRankRow( const cJSON *item, rs_rankrow_t *row ) {
	memset( row, 0, sizeof( *row ) );
	return J_IsObject( item ) && J_Int( item, "mstime", 0, INT_MAX, &row->mstime ) &&
		J_Int( item, "dfrank", 1, INT_MAX, &row->dfrank ) && J_Int( item, "userid", 0, INT_MAX, &row->userid ) &&
		J_Int( item, "timestamp", 0, INT_MAX, &row->timestamp ) && J_Int( item, "defrag_version", 0, INT_MAX, &row->defrag_version ) &&
		J_Str( item, "visname", row->visname, sizeof( row->visname ) ) &&
		J_Str( item, "strip_visname", row->strip_visname, sizeof( row->strip_visname ) ) &&
		J_Str( item, "country", row->country, sizeof( row->country ) );
}


qboolean RS_HttpDataTopList( const char *map, int physic, int mode, int serverId, int startat, int limit,
	rs_ranklist_s *list, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*rowsJson;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( limit, RS_DATA_RANK_ROWS );

	memset( list, 0, sizeof( *list ) );
	if ( !RS_RulesetRequestOk( map, physic, mode, err ) ) {
		return qfalse;
	}
	if ( max < 1 ) {
		return qtrue;
	}
	body = RS_RulesetRequest( map, physic, mode );
	// the players of this server: the API takes the server from the token
	RS_ReqBool( body, "loggedin", serverId > 0 );
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/top", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	rowsJson = J_Array( root, "rows", max, &size );
	if ( rowsJson == NULL ) {
		return RS_HttpBad( root, err, "/top" );
	}
	cJSON_ArrayForEach( item, rowsJson ) {
		if ( !RS_ParseRankRow( item, &list->row[list->count] ) ) {
			memset( list, 0, sizeof( *list ) );
			return RS_HttpBad( root, err, "/top" );
		}
		list->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataTopCombined( const char *map, int mode, int startat, rs_topcombined_t *out, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;

	memset( out, 0, sizeof( *out ) );
	if ( !RS_RulesetRequestOk( map, 0, mode, err ) ) {
		return qfalse;
	}
	body = RS_ReqNew();
	RS_ReqStr( body, "map", map, RS_DATA_MAP_LEN - 1 );
	RS_ReqInt( body, "mode", mode );
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	root = RS_HttpRun( "POST", "/top/combined", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", RS_DATA_RANK_ROWS, &size );
	if ( list == NULL || !J_Int( root, "record", 0, INT_MAX, &out->record ) ) {
		memset( out, 0, sizeof( *out ) );
		return RS_HttpBad( root, err, "/top/combined" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_topcombined_row_t *row = &out->row[out->count];

		if ( !J_IsObject( item ) || !J_Str( item, "visname", row->visname, sizeof( row->visname ) ) ||
			!J_Str( item, "strip_visname", row->strip_visname, sizeof( row->strip_visname ) ) ||
			!J_Str( item, "country", row->country, sizeof( row->country ) ) || !J_Int( item, "total", 0, INT_MAX, &row->total ) ||
			!J_Int( item, "timestamp", 0, INT_MAX, &row->timestamp ) || !J_Int( item, "dfrank", 1, INT_MAX, &row->dfrank ) ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/top/combined" );
		}
		out->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataCountryCup( const char *map, int physic, int mode, rs_countrycup_t *out, rs_err_t *err ) {
	cJSON		*root;
	const cJSON	*list;
	const cJSON	*item;
	int			size;

	memset( out, 0, sizeof( *out ) );
	if ( !RS_RulesetRequestOk( map, physic, mode, err ) ) {
		return qfalse;
	}
	root = RS_HttpRun( "POST", "/country-cup", RS_RulesetRequest( map, physic, mode ), qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "entries", RS_DATA_COUNTRY_MAX, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/country-cup" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_countrycup_entry_t	*entry = &out->entry[out->count];
		const cJSON				*ranks;
		const cJSON				*rank;
		int						n = 0;
		int						ranksCount;

		if ( !J_IsObject( item ) || !J_Str( item, "code", entry->code, sizeof( entry->code ) ) || entry->code[0] == '\0' ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/country-cup" );
		}
		ranks = J_Array( item, "ranks", 3, &ranksCount );
		if ( ranks == NULL || ranksCount != 3 ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/country-cup" );
		}
		cJSON_ArrayForEach( rank, ranks ) {
			if ( !cJSON_IsNumber( rank ) || !( rank->valuedouble >= 1.0 && rank->valuedouble <= (double)INT_MAX ) ||
				rank->valuedouble != (double)(long long)rank->valuedouble ) {
				memset( out, 0, sizeof( *out ) );
				rs_json_bad_key = "ranks";
				return RS_HttpBad( root, err, "/country-cup" );
			}
			entry->rank[n++] = (int)rank->valuedouble;
		}
		out->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataRecordsFeed( const char *mapLike, qboolean ruleset, int physic, int mode, int startat,
	rs_feedrow_t *rows, int *count, int limit, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( limit, RS_DATA_RANK_ROWS );

	*count = 0;
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	if ( ruleset && !RS_RulesetOk( physic, mode ) ) {
		return RS_BadRequest( err, "bad ruleset" );
	}
	body = RS_ReqNew();
	RS_ReqStr( body, "map_like", mapLike, RS_HTTP_TERM_CHARS );
	RS_ReqBool( body, "ruleset", ruleset );
	if ( ruleset ) {
		RS_ReqInt( body, "physic", physic );
		RS_ReqInt( body, "mode", mode );
	}
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/records-feed", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/records-feed" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_feedrow_t *row = &rows[*count];

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Int( item, "timestamp", 0, INT_MAX, &row->timestamp ) ||
			!J_Int( item, "mstime", 0, INT_MAX, &row->mstime ) || !J_Int( item, "physic", 0, 1, &row->physic ) ||
			!J_Int( item, "mode", -1, 7, &row->mode ) || !J_Int( item, "dfrank", 1, INT_MAX, &row->dfrank ) ||
			!J_Int( item, "count", 1, INT_MAX, &row->count ) || !J_Str( item, "map", row->map, sizeof( row->map ) ) ||
			!J_Str( item, "visname", row->visname, sizeof( row->visname ) ) ||
			!J_Str( item, "strip_visname", row->strip_visname, sizeof( row->strip_visname ) ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/records-feed" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


static const char *RS_PopularKind( rs_popular_kind_t kind ) {
	switch ( kind ) {
		case RS_POPULAR_MAP:		return "map";
		case RS_POPULAR_PLAYER:		return "player";
		case RS_POPULAR_COUNTRY:	return "country";
		case RS_POPULAR_MODE:		return "mode";
		default:					return NULL;
	}
}


qboolean RS_HttpDataPopular( const rs_popularreq_t *req, rs_popularrow_t *rows, int *count, int limit, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	const char	*kind = RS_PopularKind( req->kind );
	int			size;
	int			max = RS_Limit( limit, RS_DATA_PAGE_MAX );
	int			days = req->days < 0 ? 0 : ( req->days > 3650 ? 3650 : req->days );

	*count = 0;
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	if ( kind == NULL || ( req->ruleset && !RS_RulesetOk( req->physic, req->mode ) ) ) {
		return RS_BadRequest( err, "bad popular request" );
	}
	body = RS_ReqNew();
	cJSON_AddStringToObject( body, "kind", kind );
	RS_ReqInt( body, "days", days );
	RS_ReqBool( body, "ctf", req->ctf );
	RS_ReqBool( body, "ruleset", req->ruleset );
	if ( req->ruleset ) {
		RS_ReqInt( body, "physic", req->physic );
		RS_ReqInt( body, "mode", req->mode );
	}
	RS_ReqInt( body, "startat", RS_StartAt( req->startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/popular", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/popular" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_popularrow_t *row = &rows[*count];

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Str( item, "name", row->name, sizeof( row->name ) ) ||
			!J_Str( item, "detail", row->detail, sizeof( row->detail ) ) || !J_Int( item, "count", 1, INT_MAX, &row->count ) ||
			!J_Int( item, "physic", 0, 1, &row->physic ) || !J_Int( item, "mode", -1, 7, &row->mode ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/popular" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataRecentMaps( int startat, rs_recentmap_t *rows, int *count, int limit, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( limit, RS_DATA_PAGE_MAX );

	*count = 0;
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/maps/recent", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/maps/recent" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_recentmap_t *row = &rows[*count];

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Str( item, "name", row->name, sizeof( row->name ) ) ||
			!J_Str( item, "longname", row->longname, sizeof( row->longname ) ) ||
			!J_Str( item, "author", row->author, sizeof( row->author ) ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/maps/recent" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataCompare( int userid1, int userid2, const char *mapLike, int physic, int mode,
	rs_compare_order_t order, int startat, rs_comparerow_t *rows, int *count, int limit, rs_err_t *err ) {
	static const char *const	orderName[] = { "newest", "best", "worst" };
	cJSON						*root;
	cJSON						*body;
	const cJSON					*list;
	const cJSON					*item;
	int							size;
	int							max = RS_Limit( limit, RS_DATA_PAGE_MAX );

	*count = 0;
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	if ( userid1 < 1 || userid2 < 1 || !RS_RulesetOk( physic, mode ) || order < RS_COMPARE_ORDER_NEWEST || order > RS_COMPARE_ORDER_WORST ) {
		return RS_BadRequest( err, "bad compare request" );
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "user_id1", userid1 );
	RS_ReqInt( body, "user_id2", userid2 );
	RS_ReqStr( body, "map_like", mapLike, RS_HTTP_TERM_CHARS );
	RS_ReqInt( body, "physic", physic );
	RS_ReqInt( body, "mode", mode );
	cJSON_AddStringToObject( body, "order", orderName[order] );
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/compare", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/compare" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_comparerow_t *row = &rows[*count];

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Str( item, "map", row->map, sizeof( row->map ) ) ||
			!J_Int( item, "mstime1", 0, INT_MAX, &row->mstime1 ) || !J_Int( item, "mstime2", 0, INT_MAX, &row->mstime2 ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/compare" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


/* ---- records ------------------------------------------------------------------------ */

qboolean RS_HttpDataSubmitRecord( const rs_record_t *rec, const char *idempotencyId, rs_record_result_t *result, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	char		text[16];
	char		reason[24];
	int			size;
	int			age = rec->age_seconds < 0 ? 0 : ( rec->age_seconds > 604800 ? 604800 : rec->age_seconds );
	int			i;

	memset( result, 0, sizeof( *result ) );
	RS_ErrClear( err );
	// local checks of what the API would answer with a 400: no call for a record that cannot be stored
	if ( idempotencyId == NULL || strlen( idempotencyId ) != 32 ) {
		return RS_BadRequest( err, "bad record id" );
	}
	for ( i = 0; i < 32; i++ ) {
		char c = idempotencyId[i];

		if ( !( ( c >= '0' && c <= '9' ) || ( c >= 'a' && c <= 'f' ) ) ) {
			return RS_BadRequest( err, "bad record id" );
		}
	}
	if ( rec->userid < 1 || !RS_RulesetOk( rec->physic, rec->mode ) ) {
		return RS_BadRequest( err, "bad record" );
	}

	body = RS_ReqNew();
	cJSON_AddStringToObject( body, "id", idempotencyId );
	RS_ReqInt( body, "client_num", rec->clientNum < 0 ? 0 : ( rec->clientNum > 63 ? 63 : rec->clientNum ) );
	RS_ReqInt( body, "user_id", rec->userid );
	RS_ReqInt( body, "mstime", rec->mstime );
	RS_ReqInt( body, "mode", rec->mode );
	RS_ReqInt( body, "physic", rec->physic );
	RS_ReqInt( body, "defrag_version", rec->defrag_version < 0 ? 0 : rec->defrag_version );
	RS_ReqStr( body, "name", rec->name, RS_DATA_RECORD_NAME_LEN - 1 );
	RS_ReqStr( body, "map", rec->map, RS_DATA_RECORD_NAME_LEN - 1 );
	RS_ReqStr( body, "userinfo", rec->userinfo, MAX_INFO_STRING - 1 );
	RS_ReqInt( body, "age_seconds", age );
	root = RS_HttpRun( "POST", "/records/submit", body, qtrue, err );
	if ( root == NULL ) {
		return qfalse;
	}
	// 200 means stored (or stored before: replayed); the announcements are what the players are told
	if ( !J_Str( root, "result", text, sizeof( text ) ) ||
		( strcmp( text, "created" ) && strcmp( text, "improved" ) && strcmp( text, "skipped" ) ) ) {
		rs_json_bad_key = "result";
		return RS_HttpBad( root, err, "/records/submit" );
	}
	if ( cJSON_GetObjectItemCaseSensitive( root, "reason" ) != NULL && !J_Str( root, "reason", reason, sizeof( reason ) ) ) {
		return RS_HttpBad( root, err, "/records/submit" );
	}
	list = J_Array( root, "announcements", RS_DATA_ANNOUNCE_MAX, &size );
	if ( list == NULL || !J_Bool( root, "replayed", &result->replayed ) ) {
		memset( result, 0, sizeof( *result ) );
		return RS_HttpBad( root, err, "/records/submit" );
	}
	cJSON_ArrayForEach( item, list ) {
		if ( !cJSON_IsString( item ) || item->valuestring == NULL ) {
			memset( result, 0, sizeof( *result ) );
			rs_json_bad_key = "announcements";
			return RS_HttpBad( root, err, "/records/submit" );
		}
		RS_Utf8ToLatin1( item->valuestring, result->line[result->count], sizeof( result->line[0] ) );
		// a line that is empty after the conversion says nothing
		if ( result->line[result->count][0] != '\0' ) {
			result->count++;
		}
	}
	cJSON_Delete( root );
	return qtrue;
}


/* ---- maps --------------------------------------------------------------------------- */

static const char *RS_FeatureKind( rs_feature_kind_t kind ) {
	switch ( kind ) {
		case RS_FEATURE_WEAPONS:	return "weapons";
		case RS_FEATURE_ITEMS:		return "items";
		case RS_FEATURE_FUNCS:		return "funcs";
		default:					return NULL;
	}
}


static qboolean RS_ParseMapFindRow( const cJSON *item, rs_mapfindrow_t *row ) {
	memset( row, 0, sizeof( *row ) );
	return J_IsObject( item ) && J_Str( item, "map", row->map, sizeof( row->map ) ) &&
		J_Int( item, "records", 1, INT_MAX, &row->records );
}


qboolean RS_HttpDataMapFind( const rs_mapfind_req_t *req, rs_mapfind_t *out, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	cJSON		*features;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			i;

	memset( out, 0, sizeof( *out ) );
	RS_ErrClear( err );
	if ( req->featureCount < 0 ) {
		return RS_BadRequest( err, "bad feature count" );
	}
	body = RS_ReqNew();
	RS_ReqStr( body, "term", req->term, RS_HTTP_TERM_CHARS );
	features = cJSON_AddArrayToObject( body, "features" );
	for ( i = 0; i < req->featureCount && i < RS_DATA_FEATURE_MAX; i++ ) {
		const rs_mapfeature_t	*feature = &req->feature[i];
		const char				*kind = RS_FeatureKind( feature->kind );
		cJSON					*entry;

		if ( kind == NULL || feature->bit < 1 ) {
			cJSON_Delete( body );
			return RS_BadRequest( err, "bad map feature" );
		}
		entry = cJSON_CreateObject();
		cJSON_AddStringToObject( entry, "kind", kind );
		RS_ReqInt( entry, "bit", feature->bit );
		RS_ReqBool( entry, "exclude", feature->exclude );
		cJSON_AddItemToArray( features, entry );
	}
	RS_ReqBool( body, "random", req->random );
	RS_ReqInt( body, "startat", RS_StartAt( req->startat ) );
	root = RS_HttpRun( "POST", "/map/find", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", RS_DATA_FIND_ROWS, &size );
	if ( list == NULL || !J_Int( root, "total", 0, INT_MAX, &out->total ) ) {
		memset( out, 0, sizeof( *out ) );
		return RS_HttpBad( root, err, "/map/find" );
	}
	cJSON_ArrayForEach( item, list ) {
		if ( !RS_ParseMapFindRow( item, &out->row[out->count] ) ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/map/find" );
		}
		out->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


static cJSON *RS_MapRequest( const char *map ) {
	cJSON *body = RS_ReqNew();

	RS_ReqStr( body, "map", map, RS_DATA_MAP_LEN - 1 );
	return body;
}


qboolean RS_HttpDataMapInfo( const char *map, rs_mapinfo_t *out, rs_err_t *err ) {
	cJSON	*root;

	memset( out, 0, sizeof( *out ) );
	RS_ErrClear( err );
	if ( map == NULL || map[0] == '\0' ) {
		return qtrue;
	}
	root = RS_HttpRun( "POST", "/map/info", RS_MapRequest( map ), qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !J_Bool( root, "found", &out->found ) || !J_Str( root, "name", out->name, sizeof( out->name ) ) ||
		!J_Str( root, "longname", out->longname, sizeof( out->longname ) ) || !J_Str( root, "author", out->author, sizeof( out->author ) ) ||
		!J_Int( root, "weapons", 0, INT_MAX, &out->weapons ) || !J_Int( root, "items", 0, INT_MAX, &out->items ) ||
		!J_Int( root, "funcs", 0, INT_MAX, &out->funcs ) || !J_Str( root, "created", out->created, sizeof( out->created ) ) ) {
		memset( out, 0, sizeof( *out ) );
		return RS_HttpBad( root, err, "/map/info" );
	}
	cJSON_Delete( root );
	return qtrue;
}


// the rating block, the fields of MapRatesResponse (also the "rates" of a vote)
static qboolean RS_ParseMapRates( const cJSON *obj, rs_maprates_t *out ) {
	return J_IsObject( obj ) && J_Bool( obj, "found", &out->found ) &&
		J_Str( obj, "ratecount", out->ratecount, sizeof( out->ratecount ) ) &&
		J_Str( obj, "rateavg", out->rateavg, sizeof( out->rateavg ) ) &&
		J_Str( obj, "skillcount", out->skillcount, sizeof( out->skillcount ) ) &&
		J_Str( obj, "skillavg", out->skillavg, sizeof( out->skillavg ) );
}


qboolean RS_HttpDataMapRates( const char *map, rs_maprates_t *out, rs_err_t *err ) {
	cJSON	*root;

	memset( out, 0, sizeof( *out ) );
	RS_ErrClear( err );
	if ( map == NULL || map[0] == '\0' ) {
		return qtrue;
	}
	root = RS_HttpRun( "POST", "/map/rates", RS_MapRequest( map ), qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !RS_ParseMapRates( root, out ) ) {
		memset( out, 0, sizeof( *out ) );
		return RS_HttpBad( root, err, "/map/rates" );
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataMapRate( const char *map, qboolean skill, int value, const char *addr,
	rs_maprate_t *out, rs_err_t *err ) {
	cJSON	*root;
	cJSON	*body;
	char	outcome[16];

	memset( out, 0, sizeof( *out ) );
	RS_ErrClear( err );
	if ( map == NULL || map[0] == '\0' || value < 1 || value > 5 || addr == NULL || addr[0] == '\0' ) {
		return RS_BadRequest( err, "bad map rating" );
	}
	body = RS_MapRequest( map );
	RS_ReqBool( body, "skill", skill );
	RS_ReqInt( body, "value", value );
	RS_ReqStr( body, "addr", addr, 63 );
	root = RS_HttpRun( "POST", "/map/rate", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !J_Str( root, "outcome", outcome, sizeof( outcome ) ) ) {
		return RS_HttpBad( root, err, "/map/rate" );
	}
	if ( !strcmp( outcome, "nomap" ) ) {
		out->outcome = RS_RATE_NOMAP;
	} else if ( !strcmp( outcome, "already" ) || !strcmp( outcome, "voted" ) ) {
		out->outcome = !strcmp( outcome, "voted" ) ? RS_RATE_VOTED : RS_RATE_ALREADY;
		if ( !RS_ParseMapRates( cJSON_GetObjectItemCaseSensitive( root, "rates" ), &out->rates ) ) {
			memset( out, 0, sizeof( *out ) );
			rs_json_bad_key = "rates";
			return RS_HttpBad( root, err, "/map/rate" );
		}
	} else {
		rs_json_bad_key = "outcome";
		return RS_HttpBad( root, err, "/map/rate" );
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataMapRandom( const rs_maprandom_req_t *req, rs_maprandom_t *out, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( req->limit, RS_DATA_RANDOM_MAX );

	memset( out, 0, sizeof( *out ) );
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	if ( req->physic < -1 || req->physic > 1 || req->mode < -1 || req->mode > 7 ) {
		return RS_BadRequest( err, "bad random request" );
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "physic", req->physic );
	RS_ReqInt( body, "mode", req->mode );
	RS_ReqBool( body, "ctf", req->ctf );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/map/random", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/map/random" );
	}
	cJSON_ArrayForEach( item, list ) {
		if ( !RS_ParseMapFindRow( item, &out->row[out->count] ) ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/map/random" );
		}
		out->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


/* ---- servers ------------------------------------------------------------------------- */

qboolean RS_HttpDataServerList( rs_serverlist_t *out, rs_err_t *err ) {
	cJSON		*root;
	const cJSON	*list;
	const cJSON	*item;
	int			size;

	memset( out, 0, sizeof( *out ) );
	root = RS_HttpRun( "GET", "/servers", NULL, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "servers", RS_DATA_SERVERS_MAX, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/servers" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_serverrow_t *row = &out->row[out->count];

		if ( !J_IsObject( item ) || !J_Int( item, "server_id", 1, INT_MAX, &row->server_id ) ||
			!J_Str( item, "name", row->name, sizeof( row->name ) ) || !J_Str( item, "map", row->map, sizeof( row->map ) ) ||
			!J_Str( item, "address", row->address, sizeof( row->address ) ) || !J_Int( item, "players", 0, INT_MAX, &row->players ) ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/servers" );
		}
		out->count++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataServerStatus( int serverId, rs_serverstatus_t *out, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;

	memset( out, 0, sizeof( *out ) );
	RS_ErrClear( err );
	if ( serverId < 1 ) {
		return qtrue;
	}
	body = RS_ReqNew();
	RS_ReqInt( body, "server_id", serverId );
	root = RS_HttpRun( "POST", "/server/status", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "players", RS_DATA_SERVER_PLAYERS_MAX, &size );
	if ( list == NULL || !J_Bool( root, "found", &out->found ) || !J_Str( root, "name", out->name, sizeof( out->name ) ) ||
		!J_Str( root, "map", out->map, sizeof( out->map ) ) || !J_Str( root, "address", out->address, sizeof( out->address ) ) ||
		!J_Int( root, "cur_players", 0, INT_MAX, &out->curPlayers ) || !J_Int( root, "speedaward", 0, INT_MAX, &out->speedAward ) ||
		!J_Str( root, "speedaward_name", out->speedAwardName, sizeof( out->speedAwardName ) ) ) {
		memset( out, 0, sizeof( *out ) );
		return RS_HttpBad( root, err, "/server/status" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_serverplayer_t *player = &out->player[out->playerCount];

		if ( !J_IsObject( item ) || !J_Str( item, "name", player->name, sizeof( player->name ) ) ||
			!J_Bool( item, "logged_in", &player->loggedIn ) || !J_Bool( item, "spectator", &player->spectator ) ||
			!J_Int( item, "mstime", 0, INT_MAX, &player->mstime ) ) {
			memset( out, 0, sizeof( *out ) );
			return RS_HttpBad( root, err, "/server/status" );
		}
		out->playerCount++;
	}
	cJSON_Delete( root );
	return qtrue;
}


qboolean RS_HttpDataWho( int serverId, int startat, rs_whorow_t *rows, int *count, int limit, rs_err_t *err ) {
	cJSON		*root;
	cJSON		*body;
	const cJSON	*list;
	const cJSON	*item;
	int			size;
	int			max = RS_Limit( limit, RS_DATA_WHO_ROWS );

	*count = 0;
	RS_ErrClear( err );
	if ( max < 1 ) {
		return qtrue;
	}
	body = RS_ReqNew();
	// serverId 0 = every server; otherwise the API answers for the server of the token
	RS_ReqBool( body, "all", serverId <= 0 );
	RS_ReqInt( body, "startat", RS_StartAt( startat ) );
	RS_ReqInt( body, "limit", max );
	root = RS_HttpRun( "POST", "/who", body, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	list = J_Array( root, "rows", max, &size );
	if ( list == NULL ) {
		return RS_HttpBad( root, err, "/who" );
	}
	cJSON_ArrayForEach( item, list ) {
		rs_whorow_t *row = &rows[*count];

		memset( row, 0, sizeof( *row ) );
		if ( !J_IsObject( item ) || !J_Int( item, "server_id", 1, INT_MAX, &row->server_id ) ||
			!J_Int( item, "userid", 1, INT_MAX, &row->userid ) || !J_Str( item, "visname", row->visname, sizeof( row->visname ) ) ||
			!J_Str( item, "name_colors", row->name_colors, sizeof( row->name_colors ) ) ||
			!J_Str( item, "strip_visname", row->strip_visname, sizeof( row->strip_visname ) ) ) {
			*count = 0;
			return RS_HttpBad( root, err, "/who" );
		}
		( *count )++;
	}
	cJSON_Delete( root );
	return qtrue;
}


/* ---- life cycle ---------------------------------------------------------------------- */

// the session (key file, fingerprint) and the curl library; the heartbeat runs
// from RS_HttpStatusFrame() on the main thread
qboolean RS_HttpDataInit( void ) {
	return RS_HttpStatusSetup();
}


void RS_HttpDataShutdown( void ) {
	RS_HttpStatusShutdown();
}


void RS_HttpDataFrame( void ) {
	// nothing: the scheduler needs the engine state and is called by RS_Frame
}


void RS_HttpDataThreadInit( void ) {
	// the curl handle of the thread is made by its first call
}


void RS_HttpDataThreadEnd( void ) {
	RS_HttpCurlThreadEnd();
}


qboolean RS_HttpDataIsDown( void ) {
	return RS_HttpIsDown();
}


int RS_HttpDataDownSeconds( void ) {
	return RS_HttpDownSeconds();
}


qboolean RS_HttpDataPing( char *version, int size, rs_err_t *err ) {
	cJSON	*root;
	int		api = 0;
	char	backend[128];

	if ( size > 0 ) {
		version[0] = '\0';
	}
	root = RS_HttpRun( "GET", "/ping", NULL, qfalse, err );
	if ( root == NULL ) {
		return qfalse;
	}
	if ( !J_Int( root, "api", 1, 1, &api ) || !J_Str( root, "backend", backend, sizeof( backend ) ) ) {
		return RS_HttpBad( root, err, "/ping" );
	}
	Q_strncpyz( version, backend, size );
	cJSON_Delete( root );
	return qtrue;
}


/* ---- hooks of the backend (rs_data_backend.h) ------------------------------------------ */

// nothing to configure: the API server assigns the server id at the registration
static qboolean RS_HttpDataUsable( void ) {
	return qtrue;
}


static int RS_HttpDataServerIdHook( void ) {
	return RS_HttpServerId();
}


static void RS_HttpDataStatusPrintHook( void ) {
	RS_HttpStatusPrint();
	if ( RS_HttpIsDown() ) {
		Com_Printf( "  api       : down for %i s\n", RS_HttpDownSeconds() );
	} else {
		Com_Printf( "  api       : ok\n" );
	}
}


// the API server assigns the server id at registration, which comes after the log is opened
static qboolean RS_HttpDataCheatLogName( char *name, int size ) {
	Q_strncpyz( name, "server_http_cheat.log", size );
	return qtrue;
}


const rs_data_backend_t rs_data_backend_http = {
	.name			= "http",
	.Usable			= RS_HttpDataUsable,
	.ServerId		= RS_HttpDataServerIdHook,
	.MapStart		= RS_HttpStatusMapStart,
	// register-server: the first call, the heartbeat and the map change push
	.StatusFrame	= RS_HttpStatusFrame,
	.StatusPrint	= RS_HttpDataStatusPrintHook,
	.CheatLogName	= RS_HttpDataCheatLogName,
	.pingLabel		= "api ping, backend",

	.LoginStart		= RS_HttpDataLoginStart,
	.LoginCancel	= RS_HttpDataLoginCancel,
	.LoginPoll		= RS_HttpDataLoginPoll,
	.LoginPassword	= RS_HttpDataLoginPassword,
	.UserTouchLogin	= RS_HttpDataUserTouchLogin,
	.UserLogout		= RS_HttpDataUserLogout,
	.UserFind		= RS_HttpDataUserFind,
	.UserInfo		= RS_HttpDataUserInfo,
	.UserStats		= RS_HttpDataUserStats,
	.UserMapList	= RS_HttpDataUserMapList,
	.UserBeaten		= RS_HttpDataUserBeaten,
	.UserHistory	= RS_HttpDataUserHistory,
	.UserAliases	= RS_HttpDataUserAliases,
	.AdminBits		= RS_HttpDataAdminBits,
	.AdminLog		= RS_HttpDataAdminLog,
	.TimeOf			= RS_HttpDataTimeOf,
	.RankStats		= RS_HttpDataRankStats,
	.RankOfTime		= RS_HttpDataRankOfTime,
	.RankAt			= RS_HttpDataRankAt,
	.RankTies		= RS_HttpDataRankTies,
	.TopList		= RS_HttpDataTopList,
	.TopCombined	= RS_HttpDataTopCombined,
	.CountryCup		= RS_HttpDataCountryCup,
	.RecordsFeed	= RS_HttpDataRecordsFeed,
	.Popular		= RS_HttpDataPopular,
	.RecentMaps		= RS_HttpDataRecentMaps,
	.Compare		= RS_HttpDataCompare,
	.SubmitRecord	= RS_HttpDataSubmitRecord,
	.MapFind		= RS_HttpDataMapFind,
	.MapInfo		= RS_HttpDataMapInfo,
	.MapRates		= RS_HttpDataMapRates,
	.MapRate		= RS_HttpDataMapRate,
	.MapRandom		= RS_HttpDataMapRandom,
	.ServerList		= RS_HttpDataServerList,
	.ServerStatus	= RS_HttpDataServerStatus,
	.Who			= RS_HttpDataWho,
	.Init			= RS_HttpDataInit,
	.Shutdown		= RS_HttpDataShutdown,
	.Frame			= RS_HttpDataFrame,
	.ThreadInit		= RS_HttpDataThreadInit,
	.ThreadEnd		= RS_HttpDataThreadEnd,
	.IsDown			= RS_HttpDataIsDown,
	.DownSeconds	= RS_HttpDataDownSeconds,
	.Ping			= RS_HttpDataPing,
};

#endif // USE_RECORDSYSTEM && DEDICATED
