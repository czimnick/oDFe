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
// rs_chat.h -- built-in "!cmd" chat commands

#ifndef RS_CHAT_H
#define RS_CHAT_H

#include "../qcommon/q_shared.h"

// The legacy modules registered their command names in one flat list and were
// found by ModuleFindCommand().  The native port has no plugin ABI, this static
// table replaces the list.  author/description/usage are the ModuleInfo fields
// the proxy printed in "!help" (rs_modules.c M_CMD_help).
#define RS_CMD_SENSITIVE	0x01	// arguments must never reach chat, console or a log
#define RS_CMD_DIRECT		0x02	// also usable as a plain client command
									// (legacy "login" and "!login" were both registered)

typedef struct rs_cmd_s {
	const char			*name;			// without the leading '!'
	void				( *handler )( client_t *cl, int firstArg );
	int					flags;
	const char			*author;		// legacy ModuleInfo.author
	const char			*description;	// legacy ModuleInfo.description
	const char			*usage;			// legacy ModuleInfo.usage
} rs_cmd_t;

// rs_chat.c: legacy "command system busy" reply, used when a job cannot be
// created or queued
void RS_CommandBusyReply( client_t *cl );
// rs_client.c slot bookkeeping; a handler that returns without submitting a
// job has to release the slot, the job completion releases it otherwise
void RS_CommandFinished( int clientNum );

// rs_chat.c: the static command table, for "!help"
const rs_cmd_t *RS_CmdTable( int *count );
// rs_chat.c: entry of a command name, with or without the leading '!'
const rs_cmd_t *RS_CmdFind( const char *name );
// rs_chat.c: legacy print_user_cmd_to_chat(cl, 1), the "!cmd args" echo into
// the global chat.  Refuses sensitive commands through the table.
void RS_ChatEchoCommand( client_t *cl, int firstArg );

// rs_cmd_version.c
void RS_CmdVersion( client_t *cl, int firstArg );
// rs_cmd_me.c
void RS_CmdMe( client_t *cl, int firstArg );
// rs_cmd_who.c
void RS_CmdWho( client_t *cl, int firstArg );
// rs_cmd_servers.c
void RS_CmdServers( client_t *cl, int firstArg );
// rs_cmd_mapinfo.c
void RS_CmdMapInfo( client_t *cl, int firstArg );
// rs_cmd_find.c
void RS_CmdMapFind( client_t *cl, int firstArg );
// rs_cmd_recent.c
void RS_CmdRecent( client_t *cl, int firstArg );
// rs_cmd_ratemap.c
void RS_CmdRateMap( client_t *cl, int firstArg );
// rs_cmd_random.c
void RS_CmdRandom( client_t *cl, int firstArg );
// rs_cmd_time.c
void RS_CmdTime( client_t *cl, int firstArg );
void RS_CmdMyTime( client_t *cl, int firstArg );
// rs_cmd_rank.c
void RS_CmdRank( client_t *cl, int firstArg );
// rs_cmd_ranktime.c
void RS_CmdRankTime( client_t *cl, int firstArg );
// rs_cmd_top.c
void RS_CmdTop( client_t *cl, int firstArg );
// rs_cmd_rankings.c
void RS_CmdRankings( client_t *cl, int firstArg );
// rs_cmd_popular.c
void RS_CmdPopular( client_t *cl, int firstArg );
// rs_cmd_user.c
void RS_CmdUser( client_t *cl, int firstArg );
void RS_CmdMy( client_t *cl, int firstArg );
// rs_cmd_compare.c
void RS_CmdCompare( client_t *cl, int firstArg );
// rs_cmd_admin.c
void RS_CmdAdmin( client_t *cl, int firstArg );
// rs_cmd_challenge.c (the frame tick is in rs_local.h, rs_main.c calls it)
void RS_CmdChallenge( client_t *cl, int firstArg );
// rs_cmd_help.c
void RS_CmdHelp( client_t *cl, int firstArg );

// rs_cmd_login.c
void RS_CmdLogin( client_t *cl, int firstArg );
void RS_CmdLogout( client_t *cl, int firstArg );

#endif // RS_CHAT_H
