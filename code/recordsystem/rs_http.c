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
// rs_http.c -- the HTTP session of the record system, see rs_http.h

#include "rs_local.h"
#include "rs_http.h"
#include "rs_utf8.h"

#include "../libcjson/cJSON.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>

#if defined( _WIN32 )
#include <io.h>
#include <fcntl.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#endif

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

#define RS_HTTP_CANONICAL_MAX	512
#define RS_HTTP_NAME_BUF		( RS_VISNAME_LEN * 2 + 1 )

typedef struct rs_http_session_s {
	qboolean				ready;
	rs_http_config_t		cfg;
	rs_http_transport_t		transport;
	long long				( *clock )( void );
	qboolean				( *randomBytes )( unsigned char *buf, int len );
	rs_http_identity_t		id;
	char					basePath[RS_HTTP_URL_LEN];	// the path of the base URL, no trailing slash

	rs_mutex_t				lock;		// everything below
	rs_mutex_t				regLock;	// one register call at a time

	rs_http_snapshot_t		*snap;		// the last status the main thread built, NULL = none yet
	rs_http_state_t			state;
	char					denyCode[32];
	int						serverId;
	char					token[RS_HTTP_TOKEN_LEN];	// "" = none; never logged
	long long				tokenIssued;
	long long				tokenExpires;
	int						tokenValid;		// the window of the last answer, seconds
	int						hbMin;
	int						hbMax;
	long long				clockOffset;	// the API server's clock minus ours, from the Date header

	int						failures;		// register failures in a row
	long long				nextDue;		// the scheduler: next register call
	long long				nextAttempt;	// no register call before this (backoff, pending, denied)
	long long				lastAttempt;
	rs_http_trigger_t		trigger;		// what the next scheduled call reports
	qboolean				startSent;

	qboolean				down;			// circuit breaker
	long long				downSince;
	long long				nextProbe;

	int						calls;
	int						callErrors;
	int						registers;
	int						reregisters;
	char					lastError[256];
	qboolean				loggedQueueFull;
} rs_http_session_t;

static rs_http_session_t	rs_http;

static long long RS_HttpDefaultClock( void ) {
	return (long long)time( NULL );
}

static qboolean RS_HttpDefaultRandom( unsigned char *buf, int len ) {
	return Sys_RandomBytes( buf, len );
}


static long long RS_HttpNow( void ) {
	return rs_http.clock != NULL ? rs_http.clock() : RS_HttpDefaultClock();
}


static unsigned int RS_HttpRandomU32( void ) {
	unsigned char	bytes[4];
	unsigned int	value;
	long long		fallback;

	if ( rs_http.randomBytes != NULL && rs_http.randomBytes( bytes, sizeof( bytes ) ) ) {
		memcpy( &value, bytes, sizeof( value ) );
		return value;
	}
	// jitter does not need to be secret: the clock is enough when the system
	// random source fails
	fallback = RS_HttpNow() * 2654435761LL;
	return (unsigned int)( fallback ^ ( fallback >> 17 ) );
}


/* ---- helpers --------------------------------------------------------------- */

void RS_HttpIdentityFromSeed( const unsigned char seed[RS_ED25519_SEED_LEN], rs_http_identity_t *id ) {
	unsigned char	publicKey[RS_ED25519_PUBLIC_LEN];

	memset( id, 0, sizeof( *id ) );
	memcpy( id->seed, seed, sizeof( id->seed ) );
	RS_Ed25519PublicKey( seed, publicKey );
	RS_Base64UrlEncode( publicKey, sizeof( publicKey ), id->publicKey );
	RS_Sha256Hex( publicKey, sizeof( publicKey ), id->keyId );
	// 8-4-4-4-12 of the first 32 hex characters
	Com_sprintf( id->uuid, sizeof( id->uuid ), "%.8s-%.4s-%.4s-%.4s-%.12s",
		id->keyId, id->keyId + 8, id->keyId + 12, id->keyId + 16, id->keyId + 20 );
	Q_strncpyz( id->fingerprint, id->keyId, sizeof( id->fingerprint ) );
}


static void RS_HttpSetLastError( const char *text ) {
	Q_strncpyz( rs_http.lastError, text != NULL ? text : "", sizeof( rs_http.lastError ) );
}


// one log line from any thread: the log ring on a worker, never a secret in text
static void RS_HttpLog( const char *fmt, ... ) FORMAT_PRINTF( 1, 2 );
static void RS_HttpLog( const char *fmt, ... ) {
	char	text[512];
	va_list	argptr;

	va_start( argptr, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );
	RS_Log( "%s", text );
}


/* ---- key file ---------------------------------------------------------------- */

qboolean RS_HttpKeyLoadOrCreate( const char *path, unsigned char seed[RS_ED25519_SEED_LEN],
	qboolean *created, qboolean *looseMode, char *err, int errSize ) {
	int				fd;
	int				done;

	*created = qfalse;
	*looseMode = qfalse;
	err[0] = '\0';

#if defined( _WIN32 )
	fd = _open( path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE );
#else
	fd = open( path, O_WRONLY | O_CREAT | O_EXCL, 0600 );
#endif
	if ( fd >= 0 ) {
		// a new key: random seed from the OS source, written in one piece; a
		// failure removes the file again, an empty key file must never stay
		unsigned char	fresh[RS_ED25519_SEED_LEN];
		qboolean		ok = qfalse;

		if ( rs_http.randomBytes != NULL ? rs_http.randomBytes( fresh, sizeof( fresh ) ) : Sys_RandomBytes( fresh, sizeof( fresh ) ) ) {
			done = 0;
			while ( done < (int)sizeof( fresh ) ) {
#if defined( _WIN32 )
				int n = _write( fd, fresh + done, (unsigned int)( sizeof( fresh ) - done ) );
#else
				ssize_t n = write( fd, fresh + done, sizeof( fresh ) - done );
#endif
				if ( n <= 0 ) {
					break;
				}
				done += (int)n;
			}
			ok = ( done == (int)sizeof( fresh ) ) ? qtrue : qfalse;
		}
#if defined( _WIN32 )
		_close( fd );
#else
		if ( ok ) {
			fsync( fd );
		}
		close( fd );
#endif
		if ( !ok ) {
#if defined( _WIN32 )
			_unlink( path );
#else
			unlink( path );
#endif
			RS_SecureZero( fresh, sizeof( fresh ) );
			Com_sprintf( err, errSize, "cannot write the server key file" );
			return qfalse;
		}
		memcpy( seed, fresh, RS_ED25519_SEED_LEN );
		RS_SecureZero( fresh, sizeof( fresh ) );
		*created = qtrue;
		return qtrue;
	}

	if ( errno != EEXIST ) {
		Com_sprintf( err, errSize, "cannot create the server key file (errno %i)", errno );
		return qfalse;
	}

	// an existing key: exactly the 32 byte seed, never replaced
	{
		unsigned char	bytes[RS_ED25519_SEED_LEN + 1];
		int				total = 0;

#if defined( _WIN32 )
		fd = _open( path, _O_RDONLY | _O_BINARY );
#else
		fd = open( path, O_RDONLY );
#endif
		if ( fd < 0 ) {
			Com_sprintf( err, errSize, "cannot read the server key file (errno %i)", errno );
			return qfalse;
		}
#if !defined( _WIN32 )
		{
			struct stat st;

			if ( fstat( fd, &st ) == 0 && ( st.st_mode & ( S_IRWXG | S_IRWXO ) ) != 0 ) {
				*looseMode = qtrue;
			}
		}
#endif
		for ( ;; ) {
#if defined( _WIN32 )
			int n = _read( fd, bytes + total, (unsigned int)( sizeof( bytes ) - total ) );
#else
			ssize_t n = read( fd, bytes + total, sizeof( bytes ) - total );
#endif
			if ( n <= 0 ) {
				break;
			}
			total += (int)n;
			if ( total >= (int)sizeof( bytes ) ) {
				break;
			}
		}
#if defined( _WIN32 )
		_close( fd );
#else
		close( fd );
#endif
		if ( total != RS_ED25519_SEED_LEN ) {
			RS_SecureZero( bytes, sizeof( bytes ) );
			Com_sprintf( err, errSize, "the server key file does not hold exactly %i bytes, it is not replaced", RS_ED25519_SEED_LEN );
			return qfalse;
		}
		memcpy( seed, bytes, RS_ED25519_SEED_LEN );
		RS_SecureZero( bytes, sizeof( bytes ) );
	}
	return qtrue;
}


/* ---- the register-server request ------------------------------------------------ */

static cJSON *RS_HttpJsonString( cJSON *obj, const char *key, const char *latin1, int maxChars ) {
	char	utf8[RS_HTTP_NAME_BUF];

	RS_Latin1ToUtf8( latin1, maxChars, utf8, sizeof( utf8 ) );
	return cJSON_AddStringToObject( obj, key, utf8 );
}


static char *RS_HttpBuildBodyWith( const rs_http_identity_t *id, const rs_http_snapshot_t *snap,
	rs_http_trigger_t trigger, const char *nonce, int players ) {
	static const char *const	triggerName[] = { "start", "map_change", "heartbeat" };
	cJSON						*root = cJSON_CreateObject();
	cJSON						*array;
	char						*text;
	int							i;

	if ( root == NULL ) {
		return NULL;
	}
	cJSON_AddStringToObject( root, "nonce", nonce );
	cJSON_AddStringToObject( root, "public_key", id->publicKey );
	cJSON_AddStringToObject( root, "trigger", triggerName[trigger] );
	RS_HttpJsonString( root, "name", snap->name, 255 );
	if ( snap->publicIp[0] != '\0' ) {
		RS_HttpJsonString( root, "public_ip", snap->publicIp, 45 );
	}
	cJSON_AddNumberToObject( root, "port", snap->port );
	RS_HttpJsonString( root, "map", snap->map, 127 );
	cJSON_AddNumberToObject( root, "physic", snap->physic );
	cJSON_AddNumberToObject( root, "mode", snap->mode == 0 ? -1 : snap->mode );
	if ( snap->maxPlayers > 0 ) {
		cJSON_AddNumberToObject( root, "max_players", snap->maxPlayers > 64 ? 64 : snap->maxPlayers );
	}
	if ( snap->speedAwardMs > 0 ) {
		cJSON_AddNumberToObject( root, "speedaward_ms", snap->speedAwardMs );
		RS_HttpJsonString( root, "speedaward_name", snap->speedAwardName, 255 );
	}
	RS_HttpJsonString( root, "game_version", snap->gameVersion, 63 );
	RS_HttpJsonString( root, "odfe_version", snap->odfeVersion, 63 );

	array = cJSON_AddArrayToObject( root, "players" );
	for ( i = 0; array != NULL && i < players; i++ ) {
		const rs_http_player_t	*player = &snap->player[i];
		cJSON					*item = cJSON_CreateObject();

		if ( item == NULL ) {
			break;
		}
		cJSON_AddNumberToObject( item, "slot", player->slot );
		RS_HttpJsonString( item, "name", player->name, 255 );
		cJSON_AddNumberToObject( item, "uid", player->uid );
		if ( player->ip[0] != '\0' ) {
			RS_HttpJsonString( item, "ip", player->ip, 45 );
		}
		cJSON_AddNumberToObject( item, "ping", player->ping < 0 ? 0 : ( player->ping > 999 ? 999 : player->ping ) );
		cJSON_AddNumberToObject( item, "mstime", player->mstime < 0 ? 0 : player->mstime );
		if ( player->spectating[0] != '\0' ) {
			RS_HttpJsonString( item, "spectating", player->spectating, 255 );
		}
		if ( player->hasSpeedaward ) {
			cJSON_AddBoolToObject( item, "has_speedaward", 1 );
		}
		cJSON_AddItemToArray( array, item );
	}

	text = cJSON_PrintUnformatted( root );
	cJSON_Delete( root );
	return text;
}


char *RS_HttpBuildRegisterBody( const rs_http_identity_t *id, const rs_http_snapshot_t *snap,
	rs_http_trigger_t trigger, const char *nonce ) {
	int		players = snap->playerCount;
	char	*text;

	if ( players < 0 ) {
		players = 0;
	}
	if ( players > RS_HTTP_PLAYERS_MAX ) {
		players = RS_HTTP_PLAYERS_MAX;
	}
	for ( ;; ) {
		text = RS_HttpBuildBodyWith( id, snap, trigger, nonce, players );
		if ( text == NULL || (int)strlen( text ) <= RS_HTTP_MAX_REGISTER_BODY || players == 0 ) {
			return text;
		}
		// does not fit the 32 KiB of the API: leave players out, the rest
		// goes with the next heartbeat anyway
		free( text );
		players -= ( players > 8 ) ? players / 4 : 1;
	}
}


void RS_HttpRegisterSign( const rs_http_identity_t *id, const char *path, const char *timestamp,
	const char *body, int bodyLen, char signatureHex[RS_ED25519_SIGNATURE_LEN * 2 + 1] ) {
	char			bodyHash[RS_SHA256_HEX_LEN];
	char			canonical[RS_HTTP_CANONICAL_MAX];
	unsigned char	signature[RS_ED25519_SIGNATURE_LEN];

	RS_Sha256Hex( body, (size_t)bodyLen, bodyHash );
	// six lines, a single LF between them, none at the end
	Com_sprintf( canonical, sizeof( canonical ), "Q3DF-INGAME-V1\nPOST\n%s\n%s\n%s\n%s",
		path, timestamp, id->keyId, bodyHash );
	RS_Ed25519Sign( id->seed, canonical, strlen( canonical ), signature );
	RS_HexEncode( signature, sizeof( signature ), signatureHex );
}


// days since 1970-01-01 of a civil date (Howard Hinnant's algorithm)
static long long RS_HttpDaysFromCivil( int y, int m, int d ) {
	long long	era;
	int			yoe, doy, doe;

	y -= ( m <= 2 ) ? 1 : 0;
	era = ( y >= 0 ? y : y - 399 ) / 400;
	yoe = (int)( y - era * 400 );
	doy = ( 153 * ( m + ( m > 2 ? -3 : 9 ) ) + 2 ) / 5 + d - 1;
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}


qboolean RS_HttpParseDate( const char *text, long long *epoch ) {
	static const char *const	months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	int							day, year, hour, minute, second, month;
	char						mon[4];
	const char					*p = strchr( text, ',' );

	if ( p == NULL || sscanf( p + 1, " %2d %3s %4d %2d:%2d:%2d", &day, mon, &year, &hour, &minute, &second ) != 6 ) {
		return qfalse;
	}
	for ( month = 0; month < 12; month++ ) {
		if ( !Q_stricmp( mon, months[month] ) ) {
			break;
		}
	}
	if ( month == 12 || day < 1 || day > 31 || year < 1970 || year > 2200 || hour > 23 || minute > 59 || second > 60 ) {
		return qfalse;
	}
	*epoch = RS_HttpDaysFromCivil( year, month + 1, day ) * 86400LL + hour * 3600 + minute * 60 + second;
	return qtrue;
}


/* ---- error mapping ----------------------------------------------------------------- */

typedef struct rs_http_errcode_s {
	const char		*code;
	rs_errcode_t	err;
} rs_http_errcode_t;

// the table of the spec, section 4 (token_unknown/token_expired are handled by
// the caller before it gets here)
static const rs_http_errcode_t rs_http_error_codes[] = {
	{ "bad_request",			RS_ERR_BAD_REQUEST },
	{ "payload_too_large",		RS_ERR_BAD_REQUEST },
	{ "unsupported_media_type",	RS_ERR_BAD_REQUEST },
	{ "method_not_allowed",		RS_ERR_BAD_REQUEST },
	{ "id_conflict",			RS_ERR_BAD_REQUEST },
	{ "not_found",				RS_ERR_NOT_FOUND },
	{ "token_unknown",			RS_ERR_UNAVAILABLE },
	{ "token_expired",			RS_ERR_UNAVAILABLE },
	{ "bad_signature",			RS_ERR_UNAVAILABLE },
	{ "timestamp_skew",			RS_ERR_UNAVAILABLE },
	{ "replayed",				RS_ERR_UNAVAILABLE },
	{ "not_approved",			RS_ERR_DENIED },
	{ "rejected",				RS_ERR_DENIED },
	{ "disabled",				RS_ERR_DENIED },
	{ "reapproval_pending",		RS_ERR_DENIED },
	{ "denied",					RS_ERR_DENIED },
	{ "rate_limited",			RS_ERR_RATE_LIMITED },
	{ "unconfigured",			RS_ERR_UNCONFIGURED },
	{ "internal",				RS_ERR_INTERNAL },
	{ "unavailable",			RS_ERR_UNAVAILABLE },
	{ "queue_full",				RS_ERR_UNAVAILABLE },
	{ NULL,						RS_ERR_NONE }
};


// the error object of an answer: code and text (both copied, Latin1, bounded);
// qfalse when the body is not the error document
static qboolean RS_HttpParseErrorBody( const char *body, char *code, int codeSize, char *text, int textSize ) {
	cJSON		*root;
	cJSON		*error;
	cJSON		*item;

	code[0] = '\0';
	text[0] = '\0';
	if ( body == NULL || body[0] == '\0' ) {
		return qfalse;
	}
	root = cJSON_ParseWithLength( body, strlen( body ) );
	if ( root == NULL ) {
		return qfalse;
	}
	error = cJSON_GetObjectItemCaseSensitive( root, "error" );
	item = cJSON_IsObject( error ) ? cJSON_GetObjectItemCaseSensitive( error, "code" ) : NULL;
	if ( !cJSON_IsString( item ) || item->valuestring == NULL ) {
		cJSON_Delete( root );
		return qfalse;
	}
	RS_Utf8ToLatin1( item->valuestring, code, codeSize );
	item = cJSON_GetObjectItemCaseSensitive( error, "text" );
	if ( cJSON_IsString( item ) && item->valuestring != NULL ) {
		RS_Utf8ToLatin1( item->valuestring, text, textSize );
	}
	cJSON_Delete( root );
	return code[0] != '\0' ? qtrue : qfalse;
}


void RS_HttpMapError( int status, const char *body, qboolean isSubmit, rs_err_t *err ) {
	char			code[48];
	char			text[160];
	char			message[256];
	rs_errcode_t	mapped = RS_ERR_INTERNAL;
	qboolean		known = qfalse;
	int				i;

	if ( RS_HttpParseErrorBody( body, code, sizeof( code ), text, sizeof( text ) ) ) {
		for ( i = 0; rs_http_error_codes[i].code != NULL; i++ ) {
			if ( !strcmp( code, rs_http_error_codes[i].code ) ) {
				mapped = rs_http_error_codes[i].err;
				known = qtrue;
				break;
			}
		}
	}

	if ( !known ) {
		// no usable body (a proxy page): the HTTP status decides
		code[0] = '\0';
		if ( status == 401 ) {
			mapped = RS_ERR_UNAVAILABLE;
		} else if ( status == 403 ) {
			mapped = RS_ERR_DENIED;
		} else if ( status == 429 ) {
			mapped = RS_ERR_RATE_LIMITED;
		} else if ( status == 501 ) {
			mapped = RS_ERR_UNCONFIGURED;
		} else if ( status >= 500 && status <= 599 ) {
			mapped = RS_ERR_UNAVAILABLE;
		} else if ( status >= 400 && status <= 499 ) {
			mapped = RS_ERR_BAD_REQUEST;
		} else {
			mapped = RS_ERR_INTERNAL;
		}
	}

	if ( isSubmit ) {
		// the record queue retries UNAVAILABLE only: a 429 and an unexpected
		// failure of the API server must not drop a record (spec 6.4)
		if ( mapped == RS_ERR_RATE_LIMITED || ( mapped == RS_ERR_INTERNAL && status >= 500 ) ) {
			mapped = RS_ERR_UNAVAILABLE;
		}
	}

	if ( code[0] != '\0' ) {
		Com_sprintf( message, sizeof( message ), "api %i %s%s%s", status, code, text[0] != '\0' ? ": " : "", text );
	} else {
		Com_sprintf( message, sizeof( message ), "api answered http %i", status );
	}
	RS_ErrSet( err, mapped, message );
	err->limited = ( mapped == RS_ERR_UNAVAILABLE && ( status == 429 || status >= 500 ) ) ? qtrue : qfalse;
}


/* ---- URL ------------------------------------------------------------------------------ */

// scheme://host[:port][/path]: https, or http for a development host on this machine
static qboolean RS_HttpParseBaseUrl( const char *url, char *basePath, int size, qboolean *plain, char *err, int errSize ) {
	const char	*host;
	const char	*pathStart;
	char		hostText[128];
	int			hostLen;
	int			pathLen;
	int			i;

	*plain = qfalse;
	basePath[0] = '\0';
	if ( !Q_stricmpn( url, "https://", 8 ) ) {
		host = url + 8;
	} else if ( !Q_stricmpn( url, "http://", 7 ) ) {
		host = url + 7;
		*plain = qtrue;
	} else {
		Com_sprintf( err, errSize, "rs_api_url must start with https://" );
		return qfalse;
	}
	for ( i = 0; url[i] != '\0'; i++ ) {
		if ( (unsigned char)url[i] <= ' ' || url[i] == '?' || url[i] == '#' || url[i] == '\\' ) {
			Com_sprintf( err, errSize, "rs_api_url has a space, query or fragment" );
			return qfalse;
		}
	}
	pathStart = strchr( host, '/' );
	hostLen = pathStart != NULL ? (int)( pathStart - host ) : (int)strlen( host );
	if ( hostLen <= 0 || hostLen >= (int)sizeof( hostText ) || memchr( host, '@', hostLen ) != NULL ) {
		Com_sprintf( err, errSize, "rs_api_url has no usable host (credentials in the URL are not accepted)" );
		return qfalse;
	}
	memcpy( hostText, host, hostLen );
	hostText[hostLen] = '\0';
	if ( *plain ) {
		// no TLS: only for a server that runs next to the game (development, tests)
		if ( Q_stricmp( hostText, "localhost" ) && Q_stricmpn( hostText, "localhost:", 10 ) &&
			Q_stricmp( hostText, "127.0.0.1" ) && Q_stricmpn( hostText, "127.0.0.1:", 10 ) &&
			Q_stricmp( hostText, "[::1]" ) && Q_stricmpn( hostText, "[::1]:", 6 ) ) {
			Com_sprintf( err, errSize, "plain http is only accepted for localhost, use https://" );
			return qfalse;
		}
	}
	if ( pathStart != NULL ) {
		pathLen = (int)strlen( pathStart );
		while ( pathLen > 0 && pathStart[pathLen - 1] == '/' ) {
			pathLen--;
		}
		if ( pathLen >= size ) {
			Com_sprintf( err, errSize, "rs_api_url is too long" );
			return qfalse;
		}
		memcpy( basePath, pathStart, pathLen );
		basePath[pathLen] = '\0';
	}
	return qtrue;
}


/* ---- circuit breaker ----------------------------------------------------------------------- */

qboolean RS_HttpIsDown( void ) {
	qboolean down;

	RS_MutexLock( &rs_http.lock );
	down = rs_http.down;
	RS_MutexUnlock( &rs_http.lock );
	return down;
}


int RS_HttpDownSeconds( void ) {
	long long	now = RS_HttpNow();
	int			seconds = 0;

	RS_MutexLock( &rs_http.lock );
	if ( rs_http.down && now >= rs_http.downSince ) {
		seconds = (int)( now - rs_http.downSince );
	}
	RS_MutexUnlock( &rs_http.lock );
	return seconds;
}


// qtrue = skip the call: the API was down and the fail fast window is open.
// When it is over one call goes through as the probe.
static qboolean RS_HttpBreakerSkip( void ) {
	long long	now = RS_HttpNow();
	qboolean	skip = qfalse;

	RS_MutexLock( &rs_http.lock );
	if ( rs_http.down ) {
		if ( now >= rs_http.nextProbe || now < rs_http.downSince ) {
			rs_http.nextProbe = now + RS_HTTP_BREAKER_DELAY_S;
		} else {
			skip = qtrue;
		}
	}
	RS_MutexUnlock( &rs_http.lock );
	return skip;
}


// holdSeconds: a Retry-After of the API server keeps the breaker open at least that long
static void RS_HttpMarkDown( const char *why, int holdSeconds ) {
	long long	now = RS_HttpNow();
	qboolean	wasDown;
	long long	probe = now + RS_HTTP_BREAKER_DELAY_S;

	if ( holdSeconds > 0 && now + holdSeconds > probe ) {
		probe = now + ( holdSeconds > 60 ? 60 : holdSeconds );
	}
	RS_MutexLock( &rs_http.lock );
	wasDown = rs_http.down;
	if ( !wasDown ) {
		rs_http.down = qtrue;
		rs_http.downSince = now;
	}
	rs_http.nextProbe = probe;
	RS_HttpSetLastError( why );
	RS_MutexUnlock( &rs_http.lock );
	if ( !wasDown ) {
		RS_HttpLog( "^1RecordSystem: the API is unavailable (%s), failing fast for %i s.^7", why, RS_HTTP_BREAKER_DELAY_S );
	}
}


static void RS_HttpMarkUp( void ) {
	qboolean wasDown;

	RS_MutexLock( &rs_http.lock );
	wasDown = rs_http.down;
	rs_http.down = qfalse;
	rs_http.downSince = 0;
	rs_http.nextProbe = 0;
	RS_MutexUnlock( &rs_http.lock );
	if ( wasDown ) {
		RS_HttpLog( "RecordSystem: the API answers again." );
	}
}


/* ---- register ---------------------------------------------------------------------------------- */

int RS_HttpBackoffSeconds( int failures, unsigned int rnd ) {
	int delay = 1;
	int i;

	for ( i = 1; i < failures && delay < RS_HTTP_BACKOFF_MAX_S; i++ ) {
		delay *= 2;
	}
	if ( delay > RS_HTTP_BACKOFF_MAX_S ) {
		delay = RS_HTTP_BACKOFF_MAX_S;
	}
	return delay + (int)( rnd % (unsigned int)( delay / 2 + 1 ) );
}


// the body of a successful register answer
typedef struct rs_http_approved_s {
	int		serverId;
	char	fingerprint[16];
	char	token[RS_HTTP_TOKEN_LEN + 8];
	int		expiresIn;
	int		hbMin;
	int		hbMax;
} rs_http_approved_t;


static qboolean RS_HttpJsonInt( const cJSON *obj, const char *key, double min, double max, int *out ) {
	const cJSON *item = cJSON_GetObjectItemCaseSensitive( (cJSON *)obj, key );

	if ( !cJSON_IsNumber( item ) || !( item->valuedouble >= min && item->valuedouble <= max ) ||
		item->valuedouble != (double)(long long)item->valuedouble ) {
		return qfalse;
	}
	*out = (int)item->valuedouble;
	return qtrue;
}


static qboolean RS_HttpJsonText( const cJSON *obj, const char *key, char *out, int size ) {
	const cJSON *item = cJSON_GetObjectItemCaseSensitive( (cJSON *)obj, key );

	if ( !cJSON_IsString( item ) || item->valuestring == NULL ) {
		return qfalse;
	}
	RS_Utf8ToLatin1( item->valuestring, out, size );
	return qtrue;
}


static qboolean RS_HttpIsHexText( const char *text, int len ) {
	int i;

	if ( (int)strlen( text ) != len ) {
		return qfalse;
	}
	for ( i = 0; i < len; i++ ) {
		if ( !( ( text[i] >= '0' && text[i] <= '9' ) || ( text[i] >= 'a' && text[i] <= 'f' ) ) ) {
			return qfalse;
		}
	}
	return qtrue;
}


static qboolean RS_HttpParseApproved( const cJSON *root, rs_http_approved_t *out ) {
	char		status[24];
	const char	*p;
	int			i;

	memset( out, 0, sizeof( *out ) );
	if ( !cJSON_IsObject( root ) || !RS_HttpJsonText( root, "status", status, sizeof( status ) ) || strcmp( status, "approved" ) ||
		!RS_HttpJsonInt( root, "server_id", 1, 2147483647.0, &out->serverId ) ||
		!RS_HttpJsonText( root, "fingerprint", out->fingerprint, sizeof( out->fingerprint ) ) ||
		!RS_HttpJsonText( root, "token", out->token, sizeof( out->token ) ) ||
		!RS_HttpJsonInt( root, "token_expires_in", 1, 600, &out->expiresIn ) ||
		!RS_HttpJsonInt( root, "heartbeat_min", 1, 600, &out->hbMin ) ||
		!RS_HttpJsonInt( root, "heartbeat_max", 1, 600, &out->hbMax ) ) {
		return qfalse;
	}
	// q3i1_ and 43 base64url characters, nothing else goes into a header
	if ( strlen( out->token ) != RS_HTTP_TOKEN_LEN - 1 || strncmp( out->token, "q3i1_", 5 ) != 0 ) {
		return qfalse;
	}
	for ( p = out->token + 5, i = 0; i < 43; i++ ) {
		char c = p[i];

		if ( !( ( c >= 'A' && c <= 'Z' ) || ( c >= 'a' && c <= 'z' ) || ( c >= '0' && c <= '9' ) || c == '-' || c == '_' ) ) {
			return qfalse;
		}
	}
	if ( !RS_HttpIsHexText( out->fingerprint, 8 ) ) {
		return qfalse;
	}
	if ( out->hbMin > out->hbMax ) {
		int tmp = out->hbMin;

		out->hbMin = out->hbMax;
		out->hbMax = tmp;
	}
	return qtrue;
}


static void RS_HttpClearToken( void ) {
	RS_SecureZero( rs_http.token, sizeof( rs_http.token ) );
	rs_http.tokenIssued = 0;
	rs_http.tokenExpires = 0;
	rs_http.tokenValid = 0;
}


// the outcome of one register attempt that did not approve: backoff and state
static void RS_HttpRegisterFailed( rs_http_state_t state, const char *denyCode, long long retryDelay, const char *text ) {
	long long	now = RS_HttpNow();
	qboolean	changed;

	RS_MutexLock( &rs_http.lock );
	changed = ( rs_http.state != state ) || ( denyCode != NULL && strcmp( rs_http.denyCode, denyCode ) != 0 );
	rs_http.state = state;
	Q_strncpyz( rs_http.denyCode, denyCode != NULL ? denyCode : "", sizeof( rs_http.denyCode ) );
	if ( state != RS_HTTP_STATE_APPROVED ) {
		RS_HttpClearToken();
	}
	rs_http.failures++;
	rs_http.nextAttempt = now + retryDelay;
	rs_http.nextDue = now + retryDelay;
	rs_http.lastAttempt = now;
	RS_HttpSetLastError( text );
	RS_MutexUnlock( &rs_http.lock );

	// log a change of the state once, not every retry
	if ( changed ) {
		if ( state == RS_HTTP_STATE_DENIED ) {
			RS_HttpLog( "^1RecordSystem: the API server refuses this server (%s), one register call every %i s until an admin acts. Key fingerprint %s^7",
				denyCode != NULL ? denyCode : "denied", RS_HTTP_DENIED_RETRY_S, rs_http.id.fingerprint );
		} else if ( state == RS_HTTP_STATE_PENDING ) {
			RS_HttpLog( "RecordSystem: registration is pending approval by a q3df.org admin. Key fingerprint %s (check it in the approval list)", rs_http.id.fingerprint );
		} else if ( state == RS_HTTP_STATE_REAPPROVAL ) {
			RS_HttpLog( "^1RecordSystem: the server address changed, an admin has to approve it again. Key fingerprint %s^7", rs_http.id.fingerprint );
		} else {
			RS_HttpLog( "^1RecordSystem: register-server failed: %s^7", text );
		}
	}
}


// One register call (and one immediate repeat after a clock skew).  Holds regLock.
static qboolean RS_HttpRegisterLocked( rs_http_trigger_t trigger, rs_err_t *err ) {
	rs_http_snapshot_t	*snap;
	rs_http_request_t	req;
	rs_http_response_t	resp;
	char				url[RS_HTTP_URL_LEN + 64];
	char				path[RS_HTTP_URL_LEN + 64];
	long long			now;
	int					attempt;

	RS_MutexLock( &rs_http.lock );
	now = RS_HttpNow();
	if ( now < rs_http.nextAttempt ) {
		qboolean denied = ( rs_http.state == RS_HTTP_STATE_DENIED ) ? qtrue : qfalse;
		char text[128];

		Com_sprintf( text, sizeof( text ), "%s, next register call in %i s",
			denied ? "the API server refuses this server" : "registration is waiting",
			(int)( rs_http.nextAttempt - now ) );
		RS_MutexUnlock( &rs_http.lock );
		RS_ErrSet( err, denied ? RS_ERR_DENIED : RS_ERR_UNAVAILABLE, text );
		return qfalse;
	}
	snap = rs_http.snap != NULL ? (rs_http_snapshot_t *)malloc( sizeof( *snap ) ) : NULL;
	if ( snap != NULL ) {
		*snap = *rs_http.snap;
	}
	RS_MutexUnlock( &rs_http.lock );
	if ( snap == NULL ) {
		RS_ErrSet( err, RS_ERR_UNAVAILABLE, "no server status to register with yet" );
		return qfalse;
	}

	Com_sprintf( url, sizeof( url ), "%s/register-server", rs_http.cfg.url );
	Com_sprintf( path, sizeof( path ), "%s/register-server", rs_http.basePath );

	for ( attempt = 0; attempt < 2; attempt++ ) {
		unsigned char	nonceBytes[16];
		char			nonce[33];
		char			timestamp[24];
		char			signature[RS_ED25519_SIGNATURE_LEN * 2 + 1];
		char			*body;
		char			code[48];
		char			text[160];
		long long		offset;
		qboolean		answered;

		if ( rs_http.randomBytes == NULL || !rs_http.randomBytes( nonceBytes, sizeof( nonceBytes ) ) ) {
			free( snap );
			RS_ErrSet( err, RS_ERR_INTERNAL, "no system random bytes for the register nonce" );
			RS_HttpRegisterFailed( RS_HTTP_STATE_ERROR, NULL, RS_HttpBackoffSeconds( rs_http.failures + 1, 0 ), "no system random bytes" );
			return qfalse;
		}
		RS_HexEncode( nonceBytes, sizeof( nonceBytes ), nonce );

		body = RS_HttpBuildRegisterBody( &rs_http.id, snap, trigger, nonce );
		if ( body == NULL ) {
			free( snap );
			RS_ErrSet( err, RS_ERR_INTERNAL, "cannot build the register request" );
			return qfalse;
		}

		RS_MutexLock( &rs_http.lock );
		offset = rs_http.clockOffset;
		rs_http.registers++;
		RS_MutexUnlock( &rs_http.lock );
		Com_sprintf( timestamp, sizeof( timestamp ), "%lld", RS_HttpNow() + offset );
		RS_HttpRegisterSign( &rs_http.id, path, timestamp, body, (int)strlen( body ), signature );

		memset( &req, 0, sizeof( req ) );
		memset( &resp, 0, sizeof( resp ) );
		req.method = "POST";
		req.url = url;
		req.body = body;
		req.bodyLen = (int)strlen( body );
		req.keyId = rs_http.id.keyId;
		req.timestamp = timestamp;
		req.signature = signature;
		req.caFile = rs_http.cfg.caFile;
		answered = rs_http.transport( &req, &resp );
		free( body );

		if ( !answered || resp.status <= 0 ) {
			char why[200];

			Com_sprintf( why, sizeof( why ), "register-server: %s", resp.error[0] != '\0' ? resp.error : "no answer" );
			free( resp.body );
			free( snap );
			RS_HttpMarkDown( why, 0 );
			RS_HttpRegisterFailed( RS_HTTP_STATE_ERROR, NULL, RS_HttpBackoffSeconds( rs_http.failures + 1, RS_HttpRandomU32() ), why );
			RS_ErrSet( err, RS_ERR_UNAVAILABLE, why );
			return qfalse;
		}

		if ( resp.status == 200 || resp.status == 202 ) {
			cJSON *root = resp.body != NULL ? cJSON_ParseWithLength( resp.body, (size_t)resp.bodyLen ) : NULL;

			free( resp.body );
			resp.body = NULL;
			if ( resp.status == 200 ) {
				rs_http_approved_t	ok;
				qboolean			good = RS_HttpParseApproved( root, &ok );

				cJSON_Delete( root );
				if ( !good ) {
					free( snap );
					RS_HttpRegisterFailed( RS_HTTP_STATE_ERROR, NULL, RS_HttpBackoffSeconds( rs_http.failures + 1, RS_HttpRandomU32() ),
						"register-server: malformed approval answer" );
					RS_ErrSet( err, RS_ERR_INTERNAL, "register-server: malformed approval answer" );
					return qfalse;
				}
				{
					long long	done = RS_HttpNow();
					qboolean	wasApproved;
					int			oldServerId;

					RS_MutexLock( &rs_http.lock );
					wasApproved = ( rs_http.state == RS_HTTP_STATE_APPROVED ) ? qtrue : qfalse;
					oldServerId = rs_http.serverId;
					if ( strcmp( rs_http.token, ok.token ) != 0 ) {
						// a new token (the API server reuses the old one while it is valid)
						Q_strncpyz( rs_http.token, ok.token, sizeof( rs_http.token ) );
						rs_http.tokenIssued = done;
					}
					rs_http.tokenExpires = done + ok.expiresIn;
					rs_http.tokenValid = ok.expiresIn;
					rs_http.serverId = ok.serverId;
					rs_http.hbMin = ok.hbMin;
					rs_http.hbMax = ok.hbMax;
					rs_http.state = RS_HTTP_STATE_APPROVED;
					rs_http.denyCode[0] = '\0';
					rs_http.failures = 0;
					rs_http.nextAttempt = 0;
					rs_http.lastAttempt = done;
					rs_http.nextDue = done + ok.hbMin + (long long)( RS_HttpRandomU32() % (unsigned int)( ok.hbMax - ok.hbMin + 1 ) );
					rs_http.loggedQueueFull = qfalse;
					RS_HttpSetLastError( "" );
					RS_MutexUnlock( &rs_http.lock );
					if ( !wasApproved || oldServerId != ok.serverId ) {
						RS_HttpLog( "RecordSystem: registered at the API server as server %i (key fingerprint %s)", ok.serverId, rs_http.id.fingerprint );
					}
					if ( strcmp( ok.fingerprint, rs_http.id.fingerprint ) != 0 ) {
						RS_HttpLog( "^3RecordSystem: the API server reports the key fingerprint %s, this server computed %s^7", ok.fingerprint, rs_http.id.fingerprint );
					}
					RS_HttpMarkUp();
				}
				free( snap );
				return qtrue;
			} else {
				char	state[24];
				int		retryAfter = 0;
				rs_http_state_t	st = RS_HTTP_STATE_PENDING;

				if ( !cJSON_IsObject( root ) || !RS_HttpJsonText( root, "status", state, sizeof( state ) ) ||
					!RS_HttpJsonInt( root, "retry_after", 1, 3600, &retryAfter ) ) {
					cJSON_Delete( root );
					free( snap );
					RS_HttpRegisterFailed( RS_HTTP_STATE_ERROR, NULL, RS_HttpBackoffSeconds( rs_http.failures + 1, RS_HttpRandomU32() ),
						"register-server: malformed pending answer" );
					RS_ErrSet( err, RS_ERR_INTERNAL, "register-server: malformed pending answer" );
					return qfalse;
				}
				cJSON_Delete( root );
				if ( !strcmp( state, "reapproval_pending" ) ) {
					st = RS_HTTP_STATE_REAPPROVAL;
				} else if ( strcmp( state, "pending" ) != 0 ) {
					free( snap );
					RS_HttpRegisterFailed( RS_HTTP_STATE_ERROR, NULL, RS_HttpBackoffSeconds( rs_http.failures + 1, RS_HttpRandomU32() ),
						"register-server: unknown pending state" );
					RS_ErrSet( err, RS_ERR_INTERNAL, "register-server: unknown pending state" );
					return qfalse;
				}
				free( snap );
				RS_HttpRegisterFailed( st, NULL, retryAfter, "registration pending approval" );
				RS_HttpMarkUp();
				RS_ErrSet( err, RS_ERR_UNAVAILABLE, "registration pending approval" );
				return qfalse;
			}
		}

		// an error answer
		code[0] = '\0';
		text[0] = '\0';
		RS_HttpMapError( resp.status, resp.body, qfalse, err );
		( void )RS_HttpParseErrorBody( resp.body, code, sizeof( code ), text, sizeof( text ) );

		if ( resp.status == 401 && !strcmp( code, "timestamp_skew" ) && resp.dateEpoch > 0 && attempt == 0 ) {
			// our clock is off: take the API server's from the Date header and repeat once at once
			RS_MutexLock( &rs_http.lock );
			rs_http.clockOffset = resp.dateEpoch - RS_HttpNow();
			RS_MutexUnlock( &rs_http.lock );
			free( resp.body );
			continue;
		}

		free( resp.body );
		free( snap );
		if ( resp.status == 403 ) {
			RS_HttpRegisterFailed( RS_HTTP_STATE_DENIED, code[0] != '\0' ? code : "denied", RS_HTTP_DENIED_RETRY_S, err->text );
			return qfalse;
		}
		if ( resp.status == 503 || resp.status == 429 ) {
			// Retry-After (queue_full: 300, rate limited: 600) is honoured, never shorter than the backoff
			long long delay = RS_HttpBackoffSeconds( rs_http.failures + 1, RS_HttpRandomU32() );

			if ( resp.retryAfter > delay ) {
				delay = resp.retryAfter > 3600 ? 3600 : resp.retryAfter;
			}
			if ( !strcmp( code, "queue_full" ) ) {
				RS_MutexLock( &rs_http.lock );
				text[0] = rs_http.loggedQueueFull ? '\0' : 'q';
				rs_http.loggedQueueFull = qtrue;
				RS_MutexUnlock( &rs_http.lock );
				if ( text[0] == 'q' ) {
					RS_HttpLog( "^3RecordSystem: the approval queue of the API server is full, trying again later. Key fingerprint %s^7", rs_http.id.fingerprint );
				}
			}
			RS_HttpRegisterFailed( RS_HTTP_STATE_ERROR, NULL, delay, err->text );
			return qfalse;
		}
		RS_HttpRegisterFailed( RS_HTTP_STATE_ERROR, NULL, RS_HttpBackoffSeconds( rs_http.failures + 1, RS_HttpRandomU32() ), err->text );
		return qfalse;
	}

	free( snap );
	RS_ErrSet( err, RS_ERR_UNAVAILABLE, "register-server: clock skew could not be corrected" );
	return qfalse;
}


qboolean RS_HttpRegister( rs_http_trigger_t trigger, rs_err_t *err ) {
	qboolean ok;

	RS_ErrClear( err );
	if ( !rs_http.ready ) {
		RS_ErrSet( err, RS_ERR_UNCONFIGURED, "the http backend is not initialised" );
		return qfalse;
	}
	RS_MutexLock( &rs_http.regLock );
	ok = RS_HttpRegisterLocked( trigger, err );
	if ( trigger == RS_HTTP_TRIGGER_START ) {
		RS_MutexLock( &rs_http.lock );
		rs_http.startSent = qtrue;
		rs_http.trigger = RS_HTTP_TRIGGER_HEARTBEAT;
		RS_MutexUnlock( &rs_http.lock );
	}
	RS_MutexUnlock( &rs_http.regLock );
	return ok;
}


// the held token can be sent: approved, not older than 24 h, not a token the
// API server just refused (stale), inside its window (a token another thread has
// swapped in after a refusal is tried even when the local window has passed).
// Holds the lock.
static qboolean RS_HttpTokenUsable( const char *stale, long long now ) {
	return ( rs_http.state == RS_HTTP_STATE_APPROVED && rs_http.token[0] != '\0' &&
		strcmp( rs_http.token, stale ) != 0 &&
		( now < rs_http.tokenExpires || stale[0] != '\0' ) &&
		now - rs_http.tokenIssued < RS_HTTP_TOKEN_MAX_AGE_S ) ? qtrue : qfalse;
}


// A data call has no usable token or got a 401 for the token <stale>: register
// again unless another thread has done it meanwhile.  Copies the token to use.
static qboolean RS_HttpAcquireToken( const char *stale, char *token, rs_err_t *err ) {
	qboolean	ok;

	RS_MutexLock( &rs_http.lock );
	ok = RS_HttpTokenUsable( stale, RS_HttpNow() );
	if ( ok ) {
		Q_strncpyz( token, rs_http.token, RS_HTTP_TOKEN_LEN );
	}
	RS_MutexUnlock( &rs_http.lock );
	if ( ok ) {
		return qtrue;
	}

	RS_MutexLock( &rs_http.regLock );
	// another thread may have registered while this one waited for the lock
	RS_MutexLock( &rs_http.lock );
	ok = RS_HttpTokenUsable( stale, RS_HttpNow() );
	if ( ok ) {
		Q_strncpyz( token, rs_http.token, RS_HTTP_TOKEN_LEN );
	} else if ( stale[0] != '\0' ) {
		rs_http.reregisters++;
	}
	RS_MutexUnlock( &rs_http.lock );
	if ( !ok ) {
		ok = RS_HttpRegisterLocked( RS_HTTP_TRIGGER_HEARTBEAT, err );
		if ( ok ) {
			RS_MutexLock( &rs_http.lock );
			Q_strncpyz( token, rs_http.token, RS_HTTP_TOKEN_LEN );
			RS_MutexUnlock( &rs_http.lock );
		}
	}
	RS_MutexUnlock( &rs_http.regLock );
	return ok;
}


/* ---- calls ------------------------------------------------------------------------------------ */

qboolean RS_HttpCall( const char *method, const char *endpoint, const char *body, qboolean isSubmit,
	char **outBody, rs_err_t *err ) {
	char		stale[RS_HTTP_TOKEN_LEN] = "";	// the token the API server refused with a 401
	char		token[RS_HTTP_TOKEN_LEN] = "";
	qboolean	result = qfalse;
	int			bodyLen = body != NULL ? (int)strlen( body ) : 0;
	int			attempt;

	RS_ErrClear( err );
	*outBody = NULL;
	if ( !rs_http.ready ) {
		RS_ErrSet( err, RS_ERR_UNCONFIGURED, "the http backend is not initialised" );
		return qfalse;
	}
	if ( bodyLen > RS_HTTP_MAX_REQUEST_BODY ) {
		RS_ErrSet( err, RS_ERR_BAD_REQUEST, "the request is larger than the API accepts" );
		return qfalse;
	}
	if ( RS_HttpBreakerSkip() ) {
		RS_ErrSet( err, RS_ERR_UNAVAILABLE, "the API is unavailable (circuit breaker open)" );
		return qfalse;
	}

	for ( attempt = 0; attempt < 2; attempt++ ) {
		rs_http_request_t	req;
		rs_http_response_t	resp;
		char				url[RS_HTTP_URL_LEN + 64];
		qboolean			answered;

		if ( !RS_HttpAcquireToken( stale, token, err ) ) {
			goto finish;
		}

		Com_sprintf( url, sizeof( url ), "%s%s", rs_http.cfg.url, endpoint );
		memset( &req, 0, sizeof( req ) );
		memset( &resp, 0, sizeof( resp ) );
		req.method = method;
		req.url = url;
		req.body = body;
		req.bodyLen = bodyLen;
		req.bearer = token;
		req.caFile = rs_http.cfg.caFile;
		answered = rs_http.transport( &req, &resp );

		RS_MutexLock( &rs_http.lock );
		rs_http.calls++;
		RS_MutexUnlock( &rs_http.lock );

		if ( !answered || resp.status <= 0 ) {
			char why[200];

			Com_sprintf( why, sizeof( why ), "%s: %s", endpoint, resp.error[0] != '\0' ? resp.error : "no answer" );
			free( resp.body );
			RS_MutexLock( &rs_http.lock );
			rs_http.callErrors++;
			RS_MutexUnlock( &rs_http.lock );
			RS_HttpMarkDown( why, 0 );
			RS_ErrSet( err, RS_ERR_UNAVAILABLE, why );
			goto finish;
		}

		if ( resp.tooLarge ) {
			free( resp.body );
			RS_MutexLock( &rs_http.lock );
			rs_http.callErrors++;
			RS_MutexUnlock( &rs_http.lock );
			RS_ErrSet( err, RS_ERR_INTERNAL, "the answer is larger than the size cap" );
			goto finish;
		}

		if ( resp.status == 200 ) {
			RS_HttpMarkUp();
			if ( resp.body == NULL ) {
				resp.body = (char *)calloc( 1, 1 );
				if ( resp.body == NULL ) {
					RS_ErrSet( err, RS_ERR_INTERNAL, "out of memory" );
					goto finish;
				}
			}
			*outBody = resp.body;
			result = qtrue;
			goto finish;
		}

		if ( resp.status == 401 && attempt == 0 ) {
			// the token is dead (2 minute window, 24 hour age, revoked): register
			// again and repeat the call once; a 401 is answered before anything
			// ran, so the repeat is safe for every call.  If another thread has
			// swapped the token meanwhile, no register call is needed.
			Q_strncpyz( stale, token, sizeof( stale ) );
			free( resp.body );
			continue;
		}

		RS_MutexLock( &rs_http.lock );
		rs_http.callErrors++;
		RS_MutexUnlock( &rs_http.lock );
		RS_HttpMapError( resp.status, resp.body, isSubmit, err );
		if ( resp.status == 403 ) {
			// the server is known but must not use the API now: stop calling, one
			// register call every 5 minutes
			char	code[48];
			char	text[160];

			if ( !RS_HttpParseErrorBody( resp.body, code, sizeof( code ), text, sizeof( text ) ) ) {
				Q_strncpyz( code, "denied", sizeof( code ) );
			}
			RS_HttpRegisterFailed( RS_HTTP_STATE_DENIED, code, RS_HTTP_DENIED_RETRY_S, err->text );
		} else if ( resp.status >= 500 && resp.status != 501 && err->code == RS_ERR_UNAVAILABLE && !( isSubmit && resp.status == 500 ) ) {
			// an outage (502, 503, 504, a proxy page): fail fast for a while.  An
			// "internal" 500 is a bug of one endpoint, not an outage.
			RS_HttpMarkDown( err->text, resp.retryAfter );
		}
		free( resp.body );
		goto finish;
	}

	// the second 401 in a row
	RS_ErrSet( err, RS_ERR_UNAVAILABLE, "the API refused the session token twice" );
	RS_MutexLock( &rs_http.lock );
	rs_http.callErrors++;
	RS_MutexUnlock( &rs_http.lock );

finish:
	RS_SecureZero( token, sizeof( token ) );
	RS_SecureZero( stale, sizeof( stale ) );
	return result;
}


/* ---- scheduler support -------------------------------------------------------------------------- */

long long RS_HttpNextDue( void ) {
	long long due;

	RS_MutexLock( &rs_http.lock );
	due = rs_http.nextDue;
	RS_MutexUnlock( &rs_http.lock );
	return due;
}


qboolean RS_HttpDue( void ) {
	qboolean due;

	if ( !rs_http.ready ) {
		return qfalse;
	}
	RS_MutexLock( &rs_http.lock );
	due = ( RS_HttpNow() >= rs_http.nextDue ) ? qtrue : qfalse;
	RS_MutexUnlock( &rs_http.lock );
	return due;
}


void RS_HttpMapChanged( void ) {
	long long now;

	if ( !rs_http.ready ) {
		return;
	}
	now = RS_HttpNow();
	RS_MutexLock( &rs_http.lock );
	if ( rs_http.startSent ) {
		rs_http.trigger = RS_HTTP_TRIGGER_MAP_CHANGE;
	}
	// a map change is pushed at once, at most once per 5 s; a registration that
	// is in backoff, pending or denied keeps its own schedule
	if ( rs_http.state == RS_HTTP_STATE_APPROVED && rs_http.failures == 0 ) {
		long long when = rs_http.lastAttempt + 5;

		if ( when < now ) {
			when = now;
		}
		if ( when < rs_http.nextDue ) {
			rs_http.nextDue = when;
		}
	}
	RS_MutexUnlock( &rs_http.lock );
}


rs_http_trigger_t RS_HttpTakeTrigger( void ) {
	rs_http_trigger_t trigger;

	RS_MutexLock( &rs_http.lock );
	if ( !rs_http.startSent ) {
		trigger = RS_HTTP_TRIGGER_START;
	} else {
		trigger = rs_http.trigger;
		rs_http.trigger = RS_HTTP_TRIGGER_HEARTBEAT;
	}
	RS_MutexUnlock( &rs_http.lock );
	return trigger;
}


void RS_HttpSetSnapshot( const rs_http_snapshot_t *snap ) {
	rs_http_snapshot_t	*copy;

	if ( !rs_http.ready ) {
		return;
	}
	RS_MutexLock( &rs_http.lock );
	copy = rs_http.snap;
	if ( copy == NULL ) {
		copy = (rs_http_snapshot_t *)malloc( sizeof( *copy ) );
		rs_http.snap = copy;
	}
	if ( copy != NULL ) {
		*copy = *snap;
	}
	RS_MutexUnlock( &rs_http.lock );
}


const char *RS_HttpStateName( rs_http_state_t state ) {
	switch ( state ) {
		case RS_HTTP_STATE_UNREGISTERED:	return "not registered";
		case RS_HTTP_STATE_APPROVED:		return "registered";
		case RS_HTTP_STATE_PENDING:			return "pending approval";
		case RS_HTTP_STATE_REAPPROVAL:		return "re-approval pending";
		case RS_HTTP_STATE_DENIED:			return "denied";
		case RS_HTTP_STATE_ERROR:			return "register failed";
		default:							return "unknown";
	}
}


int RS_HttpServerId( void ) {
	int serverId;

	if ( !rs_http.ready ) {
		return 0;
	}
	RS_MutexLock( &rs_http.lock );
	serverId = rs_http.state == RS_HTTP_STATE_APPROVED ? rs_http.serverId : 0;
	RS_MutexUnlock( &rs_http.lock );
	return serverId;
}


void RS_HttpGetInfo( rs_http_info_t *info ) {
	long long now = RS_HttpNow();

	memset( info, 0, sizeof( *info ) );
	info->tokenAgeSeconds = -1;
	info->tokenValidSeconds = -1;
	if ( !rs_http.ready ) {
		return;
	}
	RS_MutexLock( &rs_http.lock );
	info->state = rs_http.state;
	Q_strncpyz( info->denyCode, rs_http.denyCode, sizeof( info->denyCode ) );
	info->serverId = rs_http.serverId;
	Q_strncpyz( info->fingerprint, rs_http.id.fingerprint, sizeof( info->fingerprint ) );
	Q_strncpyz( info->uuid, rs_http.id.uuid, sizeof( info->uuid ) );
	if ( rs_http.token[0] != '\0' ) {
		info->tokenAgeSeconds = (int)( now - rs_http.tokenIssued );
		info->tokenValidSeconds = (int)( rs_http.tokenExpires - now );
	}
	info->failures = rs_http.failures;
	info->nextDueSeconds = (int)( rs_http.nextDue - now );
	info->calls = rs_http.calls;
	info->callErrors = rs_http.callErrors;
	info->registers = rs_http.registers;
	info->reregisters = rs_http.reregisters;
	Q_strncpyz( info->lastError, rs_http.lastError, sizeof( info->lastError ) );
	Q_strncpyz( info->url, rs_http.cfg.url, sizeof( info->url ) );
	RS_MutexUnlock( &rs_http.lock );
}


/* ---- life cycle -------------------------------------------------------------------------------- */

static void RS_HttpPrintFingerprint( qboolean created, qboolean looseMode ) {
	Com_Printf( "RecordSystem: http backend, server key fingerprint %s (uuid %s)%s\n",
		rs_http.id.fingerprint, rs_http.id.uuid, created ? ", the key file was created" : "" );
	Com_Printf( "RecordSystem: the admin approves this server in the q3df.org approval list, the fingerprint tells the entry is this server\n" );
	if ( looseMode ) {
		Com_Printf( "^3RecordSystem: the server key file is readable by other users, run chmod 600 on it^7\n" );
	}
}


qboolean RS_HttpInit( const rs_http_config_t *cfg, rs_http_transport_t transport ) {
	unsigned char	seed[RS_ED25519_SEED_LEN];
	qboolean		created;
	qboolean		looseMode;
	qboolean		plain;
	char			err[160];

	if ( rs_http.ready ) {
		return qtrue;
	}
	if ( transport == NULL ) {
		Com_Printf( "^1RecordSystem: no http transport^7\n" );
		return qfalse;
	}
	// a clock or random hook that a test installed before the init stays
	{
		long long ( *clock )( void ) = rs_http.clock;
		qboolean ( *randomFn )( unsigned char *, int ) = rs_http.randomBytes;

		memset( &rs_http, 0, sizeof( rs_http ) );
		rs_http.clock = clock != NULL ? clock : RS_HttpDefaultClock;
		rs_http.randomBytes = randomFn != NULL ? randomFn : RS_HttpDefaultRandom;
	}
	rs_http.cfg = *cfg;
	rs_http.transport = transport;
	// no trailing slash, so the endpoint paths ("/time") append cleanly
	{
		int len = (int)strlen( rs_http.cfg.url );

		while ( len > 0 && rs_http.cfg.url[len - 1] == '/' ) {
			rs_http.cfg.url[--len] = '\0';
		}
	}
	if ( !RS_HttpParseBaseUrl( rs_http.cfg.url, rs_http.basePath, sizeof( rs_http.basePath ), &plain, err, sizeof( err ) ) ) {
		Com_Printf( "^1RecordSystem: %s^7\n", err );
		return qfalse;
	}
	if ( plain ) {
		Com_Printf( "^3RecordSystem: rs_api_url is plain http (localhost only, development): no encryption^7\n" );
	}
	if ( !RS_HttpKeyLoadOrCreate( rs_http.cfg.keyFile, seed, &created, &looseMode, err, sizeof( err ) ) ) {
		Com_Printf( "^1RecordSystem: %s (%s)^7\n", err, rs_http.cfg.keyFile );
		return qfalse;
	}
	RS_HttpIdentityFromSeed( seed, &rs_http.id );
	RS_SecureZero( seed, sizeof( seed ) );

	RS_MutexInit( &rs_http.lock );
	RS_MutexInit( &rs_http.regLock );
	rs_http.hbMin = RS_HTTP_HEARTBEAT_MIN_S;
	rs_http.hbMax = RS_HTTP_HEARTBEAT_MAX_S;
	rs_http.state = RS_HTTP_STATE_UNREGISTERED;
	rs_http.trigger = RS_HTTP_TRIGGER_START;
	rs_http.ready = qtrue;
	RS_HttpPrintFingerprint( created, looseMode );
	return qtrue;
}


void RS_HttpShutdown( void ) {
	if ( !rs_http.ready ) {
		return;
	}
	rs_http.ready = qfalse;
	RS_SecureZero( &rs_http.id, sizeof( rs_http.id ) );
	RS_SecureZero( rs_http.token, sizeof( rs_http.token ) );
	free( rs_http.snap );
	rs_http.snap = NULL;
	RS_MutexDestroy( &rs_http.lock );
	RS_MutexDestroy( &rs_http.regLock );
}


void RS_HttpSetClock( long long ( *clock )( void ) ) {
	rs_http.clock = clock;
}


void RS_HttpSetRandom( qboolean ( *randomFn )( unsigned char *buf, int len ) ) {
	rs_http.randomBytes = randomFn;
}

#endif // USE_RECORDSYSTEM && DEDICATED
