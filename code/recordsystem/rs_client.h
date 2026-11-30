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
// rs_client.h -- per client slot record system state

#ifndef RS_CLIENT_H
#define RS_CLIENT_H

// client_t and usercmd_t come from server.h, rs_local.h includes it first
#include "../qcommon/q_shared.h"

#include "rs_login.h"

#define RS_VISNAME_LEN	256		// maximum name length of the API plus the terminator

// State of the in-game device login of one slot (device login of the API).  The
// login id is known only after the start job ran; token and gen identify the
// start this state belongs to, so a completion of an older start is dropped.
typedef struct rs_login_pending_s {
	qboolean	active;		// a start or its code is pending
	int			token;		// bumped on every accepted start
	int			id;		// id of the login code, 0 while the start job runs
	int			gen;		// RS_ClientGen() of the slot at the start
	int			started;	// time(0) of the start
	int			expires;	// time(0) + RS_LOGIN_CODE_SECONDS, local copy
	char		ip[64];		// slot ip at the start, binding check of the poll
} rs_login_pending_t;

typedef struct rs_client_s {
	qboolean	connected;	// slot holds a connection (CS_CONNECTED and up)
	qboolean	active;		// client entered the world (CS_ACTIVE and up)
	qboolean	busy;			// one in-flight chat command for this client
	int			gen;		// bumped on connect, disconnect and session reset
	int			userid;		// user id after login, 0 = not logged in
	int			flood_until;	// time(0) second when the next command is allowed
	int			floodprogress;	// legacy rs_client.floodprogress, see RS_SecurityFlood
	unsigned int stalled;	// Sys_Milliseconds deadline, 0 = not stalled
	int			clamp_frames;	// consecutive usercmds the anticheat had to correct
	int			clamp_kind;		// which correction, see rs_anticheat.c
	qboolean	forcelogin_warned;
	rs_login_pending_t	login;		// device login of this slot, see rs_cmd_login.c
	char		name[MAX_NAME_LENGTH];
	char		visname[RS_VISNAME_LEN];	// name as returned by the API after login
	char		ip[64];
} rs_client_t;

extern rs_client_t rs_clients[MAX_CLIENTS];

void RS_ClientsInit( void );	// once per process
void RS_ClientsReset( void );	// end of session, invalidates outstanding jobs
void RS_ClientInvalidate( int clientNum );	// clears one slot with a new generation
rs_client_t *RS_Client( int clientNum );
int RS_ClientGen( int clientNum );
int RS_ClientNum( client_t *cl );
// main thread: engine client of a slot, NULL when the slot does not exist
client_t *RS_ClientEngine( int clientNum );
// legacy IsSpectator(): freelook or observing another player
qboolean RS_ClientIsSpectator( int clientNum );
// legacy RS_RenamePlayer(): rewrites name and df_name and tells the game.
// qfalse when the userinfo has no room for the name, which leaves the old one.
qboolean RS_RenameClient( int clientNum, const char *newname );
// the name rules of a userinfo change applied to a name from a command: broken
// colours are stripped and the visible part is cropped to the 16 characters of
// the defrag scoreboard.  qfalse when the name has characters the game cannot
// render (it must be refused instead of silently replaced)
qboolean RS_ClientNameFix( const char *name, char *out, int size );

#endif // RS_CLIENT_H
