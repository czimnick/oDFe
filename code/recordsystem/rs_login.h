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
// rs_login.h -- pure helpers of the in-game device login
//
// The device login of the API creates a one-time code on the
// game server, the player confirms it on q3df.org and the server polls the
// API for it.  The code generation, its display form, the player name that goes to
// the confirm page and the per-IP start limiter are plain functions, so they are
// tested without a server or an API (tests/unit/run_unit.sh).

#ifndef RS_LOGIN_H
#define RS_LOGIN_H

#include "../qcommon/q_shared.h"

// login code: 31 characters, no 0/1/O/I/L, shown as XXXX-XXXX
#define RS_LOGIN_CODE_LEN			8
#define RS_LOGIN_ALPHABET			"23456789ABCDEFGHJKMNPQRSTUVWXYZ"
#define RS_LOGIN_ALPHABET_LEN		( (int)( sizeof( RS_LOGIN_ALPHABET ) - 1 ) )

// the player name sent with a login code is cut to this, colour codes stripped
#define RS_LOGIN_PLAYER_NAME_LEN	32

// the player has 10 minutes to confirm a code
#define RS_LOGIN_CODE_SECONDS		600

// one batch poll of all pending codes of this server
#define RS_LOGIN_POLL_MS			3000
#define RS_LOGIN_POLL_MAX			64

// Dedicated marker of the code print line.  Two identical colour codes are
// rendered as nothing by the client, so the line reads the same for the player,
// but RS_DemoWriteServerCommands() can drop it from a server demo without
// parsing the code.
#define RS_LOGIN_DEMO_MARKER		"^7^7"

// one start per 5 s and at most 5 starts in 10 min, per bare IP of the slot
#define RS_LOGIN_START_INTERVAL		5
#define RS_LOGIN_START_MAX			5
#define RS_LOGIN_START_WINDOW		600

// the whole server: this many starts per minute and this many pending rows
#define RS_LOGIN_SERVER_START_MAX	30
#define RS_LOGIN_SERVER_START_WINDOW 60
#define RS_LOGIN_PENDING_MAX		64

// the day-old row DELETE runs at most this often (seconds)
#define RS_LOGIN_CLEANUP_INTERVAL	60

// entries of the per-IP table; the least recently used one is evicted
#define RS_LOGIN_IP_MAX				64

typedef struct rs_login_ip_limit_s {
	char				ip[64];		// bare ip of the slot, "" is a free entry
	int					seen;		// time(0) of the last accepted start
	int					starts[RS_LOGIN_START_MAX];	// time(0) of the accepted starts
	int					next;		// ring position
} rs_login_ip_limit_t;

// The start limiter of a server.  It is kept outside rs_client_t on purpose:
// RS_ClientConnect(), RS_ClientDisconnect() and RS_ClientInvalidate() clear the
// whole slot, so a limiter inside it would be reset by a reconnect loop.
typedef struct rs_login_limits_s {
	rs_login_ip_limit_t	ip[RS_LOGIN_IP_MAX];
	int					server_starts[RS_LOGIN_SERVER_START_MAX];	// time(0), ring
	int					server_next;
} rs_login_limits_t;

typedef enum {
	RS_LOGIN_START_ALLOWED = 0,
	RS_LOGIN_START_TOO_SOON,
	RS_LOGIN_START_TOO_MANY,			// this ip used its starts of the window
	RS_LOGIN_START_SERVER_LIMIT		// the whole server used its starts of the minute
} rs_login_limit_result_t;

// The output buffer needs RS_LOGIN_CODE_LEN + 1 bytes.  Rejection sampling over
// the alphabet: a byte is accepted only below the largest multiple of its
// length (248 for the 31 characters), so no character is more likely than
// another.  used is
// advanced by the bytes consumed.  qfalse when the supplied bytes ran out
// before a complete code was built, the caller draws new ones.
qboolean RS_LoginCodeFromBytes( const byte *bytes, int count, char *out, int size, int *used );
// canonical form of a code the API accepts: lower case, spaces and
// hyphens are accepted, the result is the 8 characters of the alphabet.
// qfalse when the text is not a complete code.
qboolean RS_LoginCodeNormalize( const char *in, char *out, int size );
// "XXXX-XXXX" of a code, "" when it is not one
void RS_LoginCodeDisplay( const char *code, char *out, int size );
// the player name sent with a login code: colour codes are stripped,
// only printable ASCII is kept and the result is cut to 32 characters
void RS_LoginPlayerName( const char *in, char *out, int size );

// main thread: checks the limits of one start of ip (the bare address of the
// slot) and records an accepted start.  Rejected starts are not recorded, and a
// slot without an address is not limited (the address comes from the connection
// and is never empty for a connected client).  The table starts zeroed and is
// never cleared, a disconnected slot leaves its history in it.
rs_login_limit_result_t RS_LoginLimitTry( rs_login_limits_t *limits, const char *ip, int now );
// main thread: qtrue when the day-old row DELETE may run, last is the time(0)
// of the previous cleanup, 0 = never
qboolean RS_LoginCleanupDue( int last, int now );

#endif // RS_LOGIN_H
