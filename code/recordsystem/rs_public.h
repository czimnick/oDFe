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
// rs_public.h -- record system hook interface

#ifndef RS_PUBLIC_H
#define RS_PUBLIC_H

#include "rs_process.h"

// This is the only record system header that code/server/*.c may include.
// The process exit hook lives in rs_process.h because qcommon/common.c has no
// client_t and must be able to include it.
// It is included from the bottom of server.h because the hooks use client_t
// and usercmd_t, which are declared there.
//
// The subsystem is compiled into the dedicated server only, and only when
// USE_RECORDSYSTEM=1.  In every other build each hook expands to a no-op so
// the call sites stay free of #ifdef noise.

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

void RS_Init( void );
void RS_Shutdown( void );

// SV_SpawnServer: MapEnd runs before the game progs of the old map are shut
// down, MapStart once sv.state became SS_GAME.  SV_MapRestart_f: MapRestart
// starts a new match on the same map.
void RS_MapEnd( void );
void RS_MapStart( void );
void RS_MapRestart( void );

// SV_Frame, after the game has been ticked for this frame and after
// SV_IssueNewSnapshot released the snapshot ring, before the client messages
// are sent
void RS_Frame( void );

// SV_DirectConnect, before GAME_CLIENT_CONNECT.  A non-NULL return is a deny
// reason and the connection is rejected the same way a game deny is.
const char *RS_ClientConnect( client_t *cl );
// SV_ClientEnterWorld, after GAME_CLIENT_BEGIN
void RS_ClientBegin( client_t *cl );
// SV_DropClient, before GAME_CLIENT_DISCONNECT
void RS_ClientDisconnect( client_t *cl );
// SV_UpdateUserinfo_f, after GAME_CLIENT_USERINFO_CHANGED
void RS_ClientUserinfoChanged( client_t *cl );
// SV_UpdateUserinfo_f, before GAME_CLIENT_USERINFO_CHANGED: the name rules of
// the legacy ClientUserinfoChanged() run before the game can broadcast a name
// it cannot render.  qfalse when the name had to change and the userinfo had
// no room for it, the client has to go then.
qboolean RS_ClientNamePolicy( client_t *cl );
// SV_ExecuteClientCommand, before the server command table is searched.
// qtrue swallows the command, the game never sees it.
qboolean RS_ClientCommand( client_t *cl );
// SV_ClientThink, before GAME_CLIENT_THINK.  May modify cmd.
void RS_ClientThink( client_t *cl, usercmd_t *cmd );

// SV_ClientCommand: qtrue when the command string carries a login password
qboolean RS_IsSensitiveCommand( const char *s );

// SV_ExecuteClientCommand: bracket GAME_CLIENT_COMMAND.  A game side chat
// echo while the flag is set can never be a real record line.
void RS_GameCommandBegin( void );
void RS_GameCommandEnd( void );

// game -> engine text, sv_game.c G_PRINT
void RS_GamePrint( const char *text );
// game -> client commands, clientNum -1 broadcasts
void RS_GameServerCommand( int clientNum, const char *text );

#else // !USE_RECORDSYSTEM || !DEDICATED

#define RS_Init()							((void)0)
#define RS_Shutdown()						((void)0)

#define RS_MapEnd()							((void)0)
#define RS_MapStart()						((void)0)
#define RS_MapRestart()						((void)0)

#define RS_Frame()							((void)0)

#define RS_ClientConnect( cl )				((const char *)NULL)
#define RS_ClientBegin( cl )				((void)0)
#define RS_ClientDisconnect( cl )			((void)0)
#define RS_ClientUserinfoChanged( cl )		((void)0)
#define RS_ClientNamePolicy( cl )			( qtrue )
#define RS_ClientCommand( cl )				( qfalse )
#define RS_ClientThink( cl, cmd )			((void)0)

#define RS_IsSensitiveCommand( s )			( qfalse )

#define RS_GameCommandBegin()				((void)0)
#define RS_GameCommandEnd()					((void)0)

#define RS_GamePrint( text )				((void)0)
#define RS_GameServerCommand( num, text )	((void)0)

#endif // USE_RECORDSYSTEM && DEDICATED

#endif // RS_PUBLIC_H
