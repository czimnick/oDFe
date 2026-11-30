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
// rs_http.h -- the HTTP session of the record system (the in-game API
// of q3df.org, public OpenAPI contract)
//
// What is in here: the server key (Ed25519, file with mode 0600), the signed
// register-server client (start, map change and heartbeat), the session token
// shared by the worker threads, the error mapping of the API, the circuit
// breaker and one function, RS_HttpCall(), that every endpoint call of
// rs_data_http.c goes through (bearer token, one re-register and retry on a 401).
//
// What is not in here: curl (rs_http_curl.c is one implementation of the
// transport function pointer, the unit test injects its own) and the engine
// (the main thread scheduler and the status snapshot are rs_http_status.c).  So
// this file is unit tested without a network and without a server.
//
// Secrets: the seed, the token and the signatures are never printed or logged,
// no log line of this file carries a header or a body.

#ifndef RS_HTTP_H
#define RS_HTTP_H

#include "rs_data.h"
#include "rs_crypto.h"

// ---- limits (the spec, section 8) -------------------------------------------

#define RS_HTTP_MAX_RESPONSE		( 64 * 1024 )
#define RS_HTTP_MAX_REGISTER_BODY	( 32 * 1024 )
#define RS_HTTP_MAX_REQUEST_BODY	( 8 * 1024 )
#define RS_HTTP_CONNECT_TIMEOUT_S	2
#define RS_HTTP_TOTAL_TIMEOUT_S		5
// the token is "q3i1_" and 43 base64url characters
#define RS_HTTP_TOKEN_LEN			49
// a token is never extended past this age, the register call mints a new one
#define RS_HTTP_TOKEN_MAX_AGE_S		86400
// the API server retunes these in every register answer
#define RS_HTTP_HEARTBEAT_MIN_S		30
#define RS_HTTP_HEARTBEAT_MAX_S		60
// one register call per this long while the server is denied
#define RS_HTTP_DENIED_RETRY_S		300
// fail fast this long after the API did not answer
#define RS_HTTP_BREAKER_DELAY_S		10
// the backoff after a failed register call: 1 s, 2 s, 4 s .. capped, plus up to 50 % jitter
#define RS_HTTP_BACKOFF_MAX_S		60

#define RS_HTTP_URL_LEN				256
#define RS_HTTP_PLAYERS_MAX			64

// ---- transport (one implementation: rs_http_curl.c, the unit test has its own) ----

typedef struct rs_http_request_s {
	const char	*method;		// "GET" or "POST"
	const char	*url;			// the full URL
	const char	*body;			// NULL for a GET
	int			bodyLen;
	const char	*bearer;		// the session token, NULL for register-server
	const char	*keyId;			// register-server headers, NULL otherwise
	const char	*timestamp;
	const char	*signature;
	const char	*caFile;		// NULL or "" = the library default
} rs_http_request_t;

typedef struct rs_http_response_s {
	int			status;			// HTTP status, 0 = no answer (connection, TLS, timeout)
	char		*body;			// malloc'd, NUL terminated, NULL when empty; the caller frees it
	int			bodyLen;
	int			retryAfter;		// Retry-After in seconds, 0 = none
	long long	dateEpoch;		// the Date header as unix time, 0 = none
	qboolean	tooLarge;		// the body exceeded RS_HTTP_MAX_RESPONSE and was cut off
	char		error[160];		// no answer: why (never a header or a body)
} rs_http_response_t;

// qtrue = an HTTP answer arrived (status > 0).  qfalse = no answer, error says why.
typedef qboolean ( *rs_http_transport_t )( const rs_http_request_t *req, rs_http_response_t *resp );

// ---- server identity --------------------------------------------------------

typedef struct rs_http_identity_s {
	unsigned char	seed[RS_ED25519_SEED_LEN];		// secret
	char			publicKey[RS_BASE64URL_32_LEN];	// base64url, 43 characters
	char			keyId[RS_SHA256_HEX_LEN];		// SHA-256 of the public key, 64 hex
	char			uuid[37];						// first 32 hex of the key id as 8-4-4-4-12
	char			fingerprint[9];					// first 8 hex of the key id
} rs_http_identity_t;

void RS_HttpIdentityFromSeed( const unsigned char seed[RS_ED25519_SEED_LEN], rs_http_identity_t *id );

// Reads the 32 byte seed of the key file, or creates the file (mode 0600, never
// overwriting an existing one) with a random seed.  qfalse: err says why (an
// existing file of the wrong size is an error, it is never replaced).
// *created is set when a new key was made, *looseMode when an existing file is
// readable by group or others (POSIX).  The directory has to exist.
qboolean RS_HttpKeyLoadOrCreate( const char *path, unsigned char seed[RS_ED25519_SEED_LEN],
	qboolean *created, qboolean *looseMode, char *err, int errSize );

// ---- the register-server request ---------------------------------------------

typedef struct rs_http_player_s {
	int			slot;
	char		name[RS_VISNAME_LEN];		// colored, Latin1
	int			uid;						// site user id, 0 = not logged in
	char		ip[48];						// bare host, only for the API server's country lookup
	int			ping;
	int			mstime;
	char		spectating[RS_VISNAME_LEN];	// name of the watched player or empty
	qboolean	hasSpeedaward;
} rs_http_player_t;

// the status of the server as the main thread saw it, copied into the job: the
// register call never reads engine state
typedef struct rs_http_snapshot_s {
	char				name[RS_VISNAME_LEN];	// sv_hostname
	char				publicIp[48];			// optional claim, "" = none
	int					port;
	char				map[RS_DATA_MAP_LEN];
	int					physic;					// 0 vq3, 1 cpm
	int					mode;					// 0 run, 1..7 game modes
	int					maxPlayers;
	int					speedAwardMs;
	char				speedAwardName[RS_VISNAME_LEN];
	char				gameVersion[64];
	char				odfeVersion[64];
	int					playerCount;
	rs_http_player_t	player[RS_HTTP_PLAYERS_MAX];
} rs_http_snapshot_t;

typedef enum {
	RS_HTTP_TRIGGER_START = 0,
	RS_HTTP_TRIGGER_MAP_CHANGE,
	RS_HTTP_TRIGGER_HEARTBEAT
} rs_http_trigger_t;

// The JSON body (malloc'd, the caller frees it) in the field order of the spec's
// test vector; players that do not fit RS_HTTP_MAX_REGISTER_BODY are left out.
// nonce is 32 lower case hex characters.
char *RS_HttpBuildRegisterBody( const rs_http_identity_t *id, const rs_http_snapshot_t *snap,
	rs_http_trigger_t trigger, const char *nonce );

// The canonical string of the spec (six lines, LF, no trailing LF) and its
// Ed25519 signature as 128 lower case hex characters.
void RS_HttpRegisterSign( const rs_http_identity_t *id, const char *path, const char *timestamp,
	const char *body, int bodyLen, char signatureHex[RS_ED25519_SIGNATURE_LEN * 2 + 1] );

// "Sun, 06 Nov 1994 08:49:37 GMT" -> unix time
qboolean RS_HttpParseDate( const char *text, long long *epoch );

// ---- error mapping (the spec's table, section 4) ---------------------------------

// Maps a failed answer to rs_err_t.  The error code of the JSON body decides,
// without a usable body the HTTP status does.  isSubmit: a 429 is UNAVAILABLE
// (the record queue retries it).  err->limited is set for 429 and 5xx answers.
void RS_HttpMapError( int status, const char *body, qboolean isSubmit, rs_err_t *err );

// ---- session ------------------------------------------------------------------

typedef struct rs_http_config_s {
	char	url[RS_HTTP_URL_LEN];		// base URL, e.g. https://q3df.org/api/ingame
	char	caFile[256];				// "" = the library default
	char	keyFile[512];				// <fs_homepath>/defrag/rs_server.key
	char	gameVersion[64];
	char	odfeVersion[64];
} rs_http_config_t;

typedef enum {
	RS_HTTP_STATE_UNREGISTERED = 0,	// no register call has succeeded yet
	RS_HTTP_STATE_APPROVED,			// registered, a token is held
	RS_HTTP_STATE_PENDING,			// first contact, waiting for an admin
	RS_HTTP_STATE_REAPPROVAL,		// the address changed, waiting for an admin
	RS_HTTP_STATE_DENIED,			// rejected, disabled or not approved
	RS_HTTP_STATE_ERROR				// the last register call failed (see lastError)
} rs_http_state_t;

// Main thread, once.  Loads or creates the key file, checks the URL and prints
// the key fingerprint.  qfalse: the HTTP backend cannot work (the reason was
// printed).  transport is required: RS_HttpCurlTransport, or the one of a test.
qboolean RS_HttpInit( const rs_http_config_t *cfg, rs_http_transport_t transport );
void RS_HttpShutdown( void );

// hooks for the unit test: the clock in unix seconds and the source of random bytes
void RS_HttpSetClock( long long ( *clock )( void ) );
void RS_HttpSetRandom( qboolean ( *randomFn )( unsigned char *buf, int len ) );

// Main thread: the status the next register call sends.
void RS_HttpSetSnapshot( const rs_http_snapshot_t *snap );

// Any thread (a worker or the scheduler's job): one register call with the last
// snapshot.  qtrue = approved and a token is held.  Failures set err
// (UNAVAILABLE: pending, backoff, outage; DENIED: rejected/disabled).
qboolean RS_HttpRegister( rs_http_trigger_t trigger, rs_err_t *err );

// Worker thread: one API call of rs_data_http.c.  endpoint is the path below
// the base URL ("/time"), body the JSON text (NULL for a GET).  On success
// (HTTP 200) *outBody is the malloc'd NUL terminated answer.  A 401 re-registers
// and repeats the call once.
qboolean RS_HttpCall( const char *method, const char *endpoint, const char *body, qboolean isSubmit,
	char **outBody, rs_err_t *err );

// Main thread scheduler: the unix time the next register call is due (0 = now)
// and the seconds between two heartbeats (random in the range the API server sent).
long long RS_HttpNextDue( void );
qboolean RS_HttpDue( void );
// a map change: bring the next register call forward (at most once per 5 s)
void RS_HttpMapChanged( void );
// the trigger the scheduled call reports: start until the first call was made,
// then map_change after a map change, else heartbeat
rs_http_trigger_t RS_HttpTakeTrigger( void );
// the delay of the failure number n (1 based): 1 s, 2 s, 4 s ... capped, + jitter
int RS_HttpBackoffSeconds( int failures, unsigned int rnd );

// the circuit breaker, for rs_status and RS_DataIsDown
qboolean RS_HttpIsDown( void );
int RS_HttpDownSeconds( void );

typedef struct rs_http_info_s {
	rs_http_state_t	state;
	char			denyCode[32];		// DENIED: the code of the answer
	int				serverId;			// 0 until registered
	char			fingerprint[9];
	char			uuid[37];
	int				tokenAgeSeconds;	// -1 = no token
	int				tokenValidSeconds;	// what the API server promised at the last register, -1 = no token
	int				failures;			// register failures in a row
	int				nextDueSeconds;		// seconds until the next register call, <= 0 = due
	int				calls;				// endpoint calls
	int				callErrors;
	int				registers;			// register calls that were sent
	int				reregisters;		// of them because of a 401
	char			lastError[256];
	char			url[RS_HTTP_URL_LEN];
} rs_http_info_t;

// the server id the API server assigned (0 until registered), any thread
int RS_HttpServerId( void );
void RS_HttpGetInfo( rs_http_info_t *info );
const char *RS_HttpStateName( rs_http_state_t state );

// the curl transport (rs_http_curl.c); the unit test does not link it
qboolean RS_HttpCurlTransport( const rs_http_request_t *req, rs_http_response_t *resp );
qboolean RS_HttpCurlGlobalInit( void );
void RS_HttpCurlGlobalCleanup( void );
void RS_HttpCurlThreadEnd( void );

#endif // RS_HTTP_H
