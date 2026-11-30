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
// rs_cmd_admin.c -- ported "!admin" module (modules/admin/*.c)
//
// The chat side of the server administration: the rights of a player are the
// access bits the API returns for this server, and the sub-commands are the
// rcon commands of the record system.
//
// Security.  The legacy module built a console command line from the player's
// words and handed it to SV_SendConsoleCommand():
//
//   !admin say hi; map_restart        -> "say hi; map_restart"
//   !admin map x; quit                -> "map x; quit"
//
// so any player with a single right could run every console command of the
// server (the module acknowledged that in a TODO next to cmd_say).  There is no
// console line built from player text here: every sub-command validates its
// arguments and calls the engine function the console command would have
// called, "say" passes the text as data of one chat line, and the two map
// restarts are constant strings.
//
// Deviations from the legacy modules:
//  * the console command strings are gone (see above); "say" prints the
//    "console: <text>" chat line SV_ConSay_f prints, "map" validates the name
//    (lower case, [a-z0-9_-] only, maps/<map>.bsp has to exist) before it adds
//    "map <name>" to the command buffer, "map_restart 0.1" is a constant
//  * an account without the low bit of access_bits ("account active", legacy
//    admin.c access_bits % 2) or without the bit of a sub-command is refused
//    with the legacy text; the rights are fetched in a job so the server
//    keeps running while the API call is in flight
//  * a failed rights lookup answers the shared "can't reach the record service" text
//    and runs nothing (the legacy fell through to "you do not have an admin
//    account for this server")
//  * every executed sub-command is reported to the API admin log by a job
//    (the legacy did it on the server thread); the "getips" listing is
//    logged too, which the legacy code did not do
//  * arguments are numbers only, fully parsed and range checked (the legacy
//    looked at the first character and used atoi(), so "clientkick 3abc" was
//    client 3); "ban"/"pl2spect" without a client number answer the legacy
//    "wrong number of arguments" instead of running the command with -1
//  * "promode" accepts 0 and 1, "mode" 1..7 and "mode_fastcaps" 0..7 (its own
//    help text; the legacy code rejected 0)
//  * the client number of "clientkick"/"ban"/"pl2spect"/"rename" has to be a
//    connected client, a dead slot is refused instead of being handed to the
//    console command
//  * the dispatch and the help list are one table ({name, handler, bit,
//    arghelp}); the legacy had an 11 branch if chain and 12 print calls with
//    the formats of each line
//  * "serverpw" is not wired (the legacy module never implemented it) and the
//    name is not in the table
//  * "rename" applies the defrag name rules to the new name (16 visible
//    characters, no character the game cannot render, broken colours stripped)
//    and answers the "invalid parameter" text when the name or the userinfo
//    write is refused; the legacy renamed with the raw chat word
//  * the audit line is written first and a state-changing sub-command is
//    refused when it cannot be queued, so no command runs unlogged (the legacy
//    module printed one console line and ran it anyway).  "getips" is a
//    read-only listing and is answered even when its line is lost
//  * "getips" skips the inactive slots and packs its lines into a few print
//    commands: one command per slot dropped the asking client with "Server
//    command overflow" at sv_maxclients 64

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <errno.h>
#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// legacy admin.h MAX_LINELENGTH: the console command buffer and the maximum
// parameter length of the API admin log
#define RS_ADMIN_PARAM_LEN		128
#define RS_ADMIN_ARG_MAX		8		// words behind the sub-command
#define RS_ADMIN_MAP_LEN		64

// exact messages of modules/admin/admin.c and commands.c
#define RS_ADMIN_VERSION			"chat \"^3Module version: 1.0.1.1\""
#define RS_ADMIN_NEED_LOGIN			"chat \"^1You have to log in to use admin commands.\""
#define RS_ADMIN_NOT_A_COMMAND		"chat \"^3Admin command ^1not^3 recognised.^7\""
#define RS_ADMIN_DENIAL				"chat \"^1You are not authorised to use this admin command.\""
#define RS_ADMIN_USE_HELP			"chat \"^3Try ^5!admin help^3 for more information.\""
#define RS_ADMIN_ACCOUNT_NOT_ACTIVE	"chat \"^3Sorry, you do not have an admin account for this server.^7\""
#define RS_ADMIN_WRONG_PARAM_COUNT	"chat \"^1Wrong number of arguments.\""
#define RS_ADMIN_INVALID_PARAM		"chat \"^1Invalid ^3parameter.\""
// a command that changes the server state is not executed when its audit line
// cannot be queued (the legacy module ran it and only printed a console line)
#define RS_ADMIN_NOT_LOGGED			"chat \"^1The admin log could not be written, the command was not executed.^7\""
#define RS_ADMIN_HELP_HEADER		"print \"^3List of avalable admin commands:^7\n\""

// the rights of modules/admin/admin.h.  The values are the bit positions of
// the access bits of the API ("has to match the API"), so they must never be
// renumbered.
typedef enum {
	RS_ADMIN_SAY = 1,
	RS_ADMIN_MAP,
	RS_ADMIN_MAPRESTART,
	RS_ADMIN_CLIENTKICK,
	RS_ADMIN_PROMODE,
	RS_ADMIN_MODE,
	RS_ADMIN_BAN,
	RS_ADMIN_SERVERPW,		// never implemented, not in the table
	RS_ADMIN_MODE_FASTCAPS,
	RS_ADMIN_GET_IPS,
	RS_ADMIN_PL2SPECT,
	RS_ADMIN_RENAME
} rs_admin_cmd_t;

// legacy "account active": the low bit of access_bits, no command uses it
#define RS_ADMIN_ACTIVE_BIT		0

// the legacy "rs_ban <num> 60" of cmd_ban(): 60 minutes
#define RS_ADMIN_BAN_MINUTES	60

// the name "rename" falls back to, legacy cmd_rename(): strncpy(name, "player")
#define RS_ADMIN_RENAME_DEFAULT	"player"

typedef struct rs_admin_s {
	int				userid;			// user id of the account
	int				server_id;		// server id of the record system
	char			sub[RS_CMDLIB_ARG_LEN];
	int				argc;
	char			arg[RS_ADMIN_ARG_MAX][RS_CMDLIB_ARG_LEN];
	unsigned int	access_bits;
	qboolean		lookup_failed;
	char			error[256];
} rs_admin_s;

typedef struct rs_admin_entry_s {
	const char	*name;
	void		( *handler )( client_t *cl, const rs_admin_s *admin );
	int			bit;			// RS_ADMIN_* bit position, -1 = no right needed
	const char	*arghelp;		// the rest of the help line, colours included
} rs_admin_entry_t;


static void RS_AdminHelp( client_t *cl, const rs_admin_s *admin );
static void RS_AdminSay( client_t *cl, const rs_admin_s *admin );
static void RS_AdminMap( client_t *cl, const rs_admin_s *admin );
static void RS_AdminMapRestart( client_t *cl, const rs_admin_s *admin );
static void RS_AdminClientKick( client_t *cl, const rs_admin_s *admin );
static void RS_AdminPromode( client_t *cl, const rs_admin_s *admin );
static void RS_AdminMode( client_t *cl, const rs_admin_s *admin );
static void RS_AdminModeFastcaps( client_t *cl, const rs_admin_s *admin );
static void RS_AdminGetIps( client_t *cl, const rs_admin_s *admin );
static void RS_AdminPl2Spect( client_t *cl, const rs_admin_s *admin );
static void RS_AdminBan( client_t *cl, const rs_admin_s *admin );
static void RS_AdminRename( client_t *cl, const rs_admin_s *admin );

static const rs_admin_entry_t rs_admin_table[] = {
	{ "help",			RS_AdminHelp,		-1,					"^7\n" },
	{ "say",			RS_AdminSay,		RS_ADMIN_SAY,		" <text>^7\n" },
	{ "map",			RS_AdminMap,		RS_ADMIN_MAP,		" <map>^7\n" },
	{ "map_restart",	RS_AdminMapRestart,	RS_ADMIN_MAPRESTART,	"^7\n" },
	{ "clientkick",		RS_AdminClientKick,	RS_ADMIN_CLIENTKICK,	" <playerid>^7\n" },
	{ "promode",		RS_AdminPromode,	RS_ADMIN_PROMODE,	" [0|1]^7\n" },
	{ "mode",			RS_AdminMode,		RS_ADMIN_MODE,		" <1|2|3|4|5|6|7>^7\n" },
	{ "mode_fastcaps",	RS_AdminModeFastcaps,	RS_ADMIN_MODE_FASTCAPS,	" <0|1|2|3|4|5|6|7>\n" },
	{ "getips",			RS_AdminGetIps,		RS_ADMIN_GET_IPS,	"\n" },
	{ "pl2spect",		RS_AdminPl2Spect,	RS_ADMIN_PL2SPECT,	" <playerid>\n" },
	{ "ban",			RS_AdminBan,		RS_ADMIN_BAN,		" <playerid>\n" },
	{ "rename",			RS_AdminRename,		RS_ADMIN_RENAME,	" <playerid> [new name]\n" },
};

#define RS_ADMIN_COUNT	( (int)( sizeof( rs_admin_table ) / sizeof( rs_admin_table[0] ) ) )


/* ---- helpers --------------------------------------------------------------- */

// a client slot the engine holds a connection for
static qboolean RS_AdminClientConnected( int clientNum ) {
	if ( svs.clients == NULL || clientNum < 0 || clientNum >= sv.maxclients ) {
		return qfalse;
	}
	return ( svs.clients[clientNum].state >= CS_CONNECTED ) ? qtrue : qfalse;
}


// a client that is in the world, the state the punishment commands need
static qboolean RS_AdminClientActive( int clientNum ) {
	if ( svs.clients == NULL || clientNum < 0 || clientNum >= sv.maxclients ) {
		return qfalse;
	}
	return ( svs.clients[clientNum].state == CS_ACTIVE ) ? qtrue : qfalse;
}


/*
===============
RS_AdminJoin

The legacy strncat() loop of commands.c and the legacy admin module: one space in front of
every word (" say hello"), cut to size - 1 bytes.  The first word of the
"say" text is not prefixed, because the console tokenizer ate the double space
the legacy built.
===============
*/
static void RS_AdminJoin( char *buf, int size, const char *const *words, int count, qboolean leadingSpace ) {
	int used = 0;
	int i;

	buf[0] = '\0';
	for ( i = 0; i < count; i++ ) {
		int len;

		if ( words[i] == NULL ) {
			continue;
		}
		if ( leadingSpace || used > 0 ) {
			if ( used + 1 >= size ) {
				break;
			}
			buf[used++] = ' ';
			buf[used] = '\0';
		}
		len = (int)strlen( words[i] );
		if ( used + len >= size ) {
			len = size - 1 - used;
		}
		memcpy( buf + used, words[i], len );
		used += len;
		buf[used] = '\0';
	}
}


/*
===============
RS_AdminLogWork / RS_AdminLog

The report of the legacy admin module log_command(), as a job: the parameter is
every word of the command with its leading space, escaped and cut to 128 bytes.
===============
*/
typedef struct rs_adminlog_s {
	int		userid;
	int		server_id;
	int		access_id;
	char	parameter[RS_ADMIN_PARAM_LEN + 1];
	char	error[256];
} rs_adminlog_t;


static void RS_AdminLogWork( rs_job_t *job ) {
	rs_adminlog_t	*log = (rs_adminlog_t *)RS_JobData( job );
	rs_err_t		err;

	if ( !RS_DataAdminLog( log->userid, log->server_id, log->access_id, log->parameter, &err ) ) {
		Q_strncpyz( log->error, err.text, sizeof( log->error ) );
	}
}


static void RS_AdminLogDone( rs_job_t *job ) {
	rs_adminlog_t	*log = (rs_adminlog_t *)RS_JobData( job );

	if ( log->error[0] != '\0' ) {
		Com_Printf( "^1RecordSystem: admin log write failed: %s^7\n", log->error );
	}
}


static qboolean RS_AdminLog( const rs_admin_s *admin, int access_id ) {
	const char		*words[RS_ADMIN_ARG_MAX + 1];
	rs_adminlog_t	*log;
	rs_job_t		*job;
	int				i;

	words[0] = admin->sub;
	for ( i = 0; i < admin->argc; i++ ) {
		words[i + 1] = admin->arg[i];
	}

	log = (rs_adminlog_t *)calloc( 1, sizeof( *log ) );
	if ( log == NULL ) {
		Com_Printf( "^1RecordSystem: out of memory, admin command not logged^7\n" );
		return qfalse;
	}
	log->userid = admin->userid;
	log->server_id = admin->server_id;
	log->access_id = access_id;
	RS_AdminJoin( log->parameter, sizeof( log->parameter ), words, admin->argc + 1, qtrue );

	job = RS_JobNew( -1, RS_AdminLogWork, RS_AdminLogDone );
	if ( job == NULL ) {
		free( log );
		Com_Printf( "^1RecordSystem: out of memory, admin command not logged^7\n" );
		return qfalse;
	}
	RS_JobSetData( job, log, NULL );
	if ( !RS_JobSubmit( job ) ) {
		Com_Printf( "^1RecordSystem: job queue full, admin command not logged^7\n" );
		return qfalse;
	}
	return qtrue;
}


/* ---- the sub-commands ------------------------------------------------------ */

/*
===============
RS_AdminSay

legacy cmd_say(): "say <words>" on the server console, which SV_ConSay_f turns
into the chat line "console: <words>".  The words are data of that chat line
here, so a ";" or a newline in them cannot start a console command.
===============
*/
static void RS_AdminSay( client_t *cl, const rs_admin_s *admin ) {
	const char	*words[RS_ADMIN_ARG_MAX];
	char		text[RS_ADMIN_PARAM_LEN + 1];
	char		escaped[RS_ADMIN_PARAM_LEN * 2 + 1];
	int			i;

	if ( admin->argc < 1 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}
	for ( i = 0; i < admin->argc; i++ ) {
		words[i] = admin->arg[i];
	}
	RS_AdminJoin( text, sizeof( text ), words, admin->argc, qfalse );

	if ( !RS_AdminLog( admin, RS_ADMIN_SAY ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}

	RS_ChatEscape( text, escaped, sizeof( escaped ) );
	SV_SendServerCommand( NULL, "chat \"console: %s\"", escaped );
}


/*
===============
RS_AdminMapName / RS_AdminMapExists

A map name of a command: lower case, [a-z0-9_-] only (a path separator, a space,
a quote or a ";" cannot be part of a map name), and the map has to be in the
filesystem, the check SV_Map_f does before it spawns the server.
===============
*/
static qboolean RS_AdminMapName( const char *in, char *out, int size ) {
	int len = 0;

	while ( *in != '\0' ) {
		char c = *in++;

		if ( c >= 'A' && c <= 'Z' ) {
			c = (char)( c - 'A' + 'a' );
		}
		if ( !( ( c >= 'a' && c <= 'z' ) || ( c >= '0' && c <= '9' ) || c == '_' || c == '-' ) ) {
			return qfalse;
		}
		if ( len + 1 >= size ) {
			return qfalse;
		}
		out[len++] = c;
	}
	out[len] = '\0';
	return ( len > 0 ) ? qtrue : qfalse;
}


static qboolean RS_AdminMapExists( const char *map ) {
	char	expanded[MAX_QPATH];
	int		len;

	Com_sprintf( expanded, sizeof( expanded ), "maps/%s.bsp", map );
	// bypass the pure check so a downloaded map can be started, like SV_Map_f
	FS_BypassPure();
	len = FS_FOpenFileRead( expanded, NULL, qfalse );
	FS_RestorePure();

	return ( len != -1 ) ? qtrue : qfalse;
}


static void RS_AdminMap( client_t *cl, const rs_admin_s *admin ) {
	char	map[RS_ADMIN_MAP_LEN];
	char	command[RS_ADMIN_MAP_LEN + 16];

	if ( admin->argc < 1 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}
	if ( !RS_AdminMapName( admin->arg[0], map, sizeof( map ) ) || !RS_AdminMapExists( map ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	if ( !RS_AdminLog( admin, RS_ADMIN_MAP ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}

	// the name is validated, the quotes only keep the command buffer reader
	// from seeing a part of it as a second word
	Com_sprintf( command, sizeof( command ), "map \"%s\"\n", map );
	Cbuf_AddText( command );
}


static void RS_AdminMapRestart( client_t *cl, const rs_admin_s *admin ) {
	if ( admin->argc != 0 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}

	if ( !RS_AdminLog( admin, RS_ADMIN_MAPRESTART ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}
	// the legacy "map_restart 0.1": a delay of atoi( "0.1" ) = 0, an immediate
	// restart of the map
	Cbuf_AddText( "map_restart 0.1\n" );
}


static void RS_AdminClientKick( client_t *cl, const rs_admin_s *admin ) {
	int clientNum;

	if ( admin->argc < 1 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}
	if ( !RS_ParseInt( admin->arg[0], 0, sv.maxclients - 1, &clientNum ) ||
		!RS_AdminClientConnected( clientNum ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	if ( !RS_AdminLog( admin, RS_ADMIN_CLIENTKICK ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}
	// the reason the console "clientkick" (SV_KickNum_f) drops a client with
	SV_DropClient( svs.clients + clientNum, "was kicked" );
	svs.clients[clientNum].lastPacketTime = svs.time;
}


static void RS_AdminPromode( client_t *cl, const rs_admin_s *admin ) {
	int value = 1;	// legacy default without an argument

	if ( admin->argc >= 1 && !RS_ParseInt( admin->arg[0], 0, 1, &value ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	if ( !RS_AdminLog( admin, RS_ADMIN_PROMODE ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}
	// the legacy "df_promode <n>; map_restart 0.1", the cvar needs a restart
	Cvar_Set( "df_promode", va( "%i", value ) );
	Cbuf_AddText( "map_restart 0.1\n" );
}


static void RS_AdminMode( client_t *cl, const rs_admin_s *admin ) {
	int value;

	if ( admin->argc < 1 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}
	if ( !RS_ParseInt( admin->arg[0], 1, 7, &value ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	if ( !RS_AdminLog( admin, RS_ADMIN_MODE ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}
	Cvar_Set( "df_mode", va( "%i", value ) );
	Cbuf_AddText( "map_restart 0.1\n" );
}


static void RS_AdminModeFastcaps( client_t *cl, const rs_admin_s *admin ) {
	int value;

	if ( admin->argc < 1 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}
	// the help text of the legacy module says 0..7, its check rejected 0
	if ( !RS_ParseInt( admin->arg[0], 0, 7, &value ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	if ( !RS_AdminLog( admin, RS_ADMIN_MODE_FASTCAPS ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}
	Cvar_Set( "df_mode_fastcaps", va( "%i", value ) );
	Cbuf_AddText( "map_restart 0.1\n" );
}


static void RS_AdminBan( client_t *cl, const rs_admin_s *admin ) {
	rs_client_t	*rscl;
	int			clientNum;

	if ( admin->argc < 1 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}
	if ( !RS_ParseInt( admin->arg[0], 0, sv.maxclients - 1, &clientNum ) ||
		!RS_AdminClientActive( clientNum ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	rscl = RS_Client( clientNum );

	if ( !RS_AdminLog( admin, RS_ADMIN_BAN ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}
	// the legacy "rs_ban <num> 60", which is the temp ban of rs_cmds.c
	// (reason string included, so the players see the same line)
	RS_TempBanAdd( rscl->ip, (time_t)RS_ADMIN_BAN_MINUTES * 60 );
	SV_DropClient( svs.clients + clientNum, "^7was kicked by serveradmin." );
	Com_Printf( "[%i] was kickbanned by serveradmin.\n", clientNum );
}


static void RS_AdminPl2Spect( client_t *cl, const rs_admin_s *admin ) {
	int clientNum;

	if ( admin->argc < 1 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}
	if ( !RS_ParseInt( admin->arg[0], 0, sv.maxclients - 1, &clientNum ) ||
		!RS_AdminClientActive( clientNum ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	if ( !RS_AdminLog( admin, RS_ADMIN_PL2SPECT ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}
	// the console "pl2spect" runs the game "team spectator" command
	RS_GameClientCommand( clientNum, "team spectator" );
}


static void RS_AdminRename( client_t *cl, const rs_admin_s *admin ) {
	const char	*name;
	char		fixed[MAX_NAME_LENGTH];
	int			clientNum;

	if ( admin->argc < 1 ) {
		SV_SendServerCommand( cl, RS_ADMIN_WRONG_PARAM_COUNT );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}
	if ( !RS_ParseInt( admin->arg[0], 0, sv.maxclients - 1, &clientNum ) ||
		!RS_AdminClientActive( clientNum ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	// The name is chat text, so it gets the defrag name rules a userinfo change
	// gets: the visible part is cropped to the scoreboard width and a name with
	// characters the game cannot render is refused here instead of being
	// replaced silently.  The legacy module renamed with the raw word.
	name = ( admin->argc > 1 ) ? admin->arg[1] : RS_ADMIN_RENAME_DEFAULT;
	if ( !RS_ClientNameFix( name, fixed, sizeof( fixed ) ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
		return;
	}

	if ( !RS_AdminLog( admin, RS_ADMIN_RENAME ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_LOGGED );
		return;
	}

	if ( !RS_RenameClient( clientNum, fixed ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_INVALID_PARAM );
	}
}


static void RS_AdminGetIps( client_t *cl, const rs_admin_s *admin ) {
	char			name[MAX_NAME_LENGTH];
	rs_client_t		*rscl;
	rs_linepack_t	pack;
	int				i;

	// read-only: a listing is answered even when its audit line is lost
	RS_AdminLog( admin, RS_ADMIN_GET_IPS );

	// A line per slot would be 65 commands at sv_maxclients 64, which drops the
	// asking client with "Server command overflow".  Inactive slots are skipped
	// and the lines are packed into a few print commands.
	RS_LinePackInit( &pack );
	RS_LinePackAdd( &pack, cl, " [userid] <name>: <ip address>\n" );
	for ( i = 0; svs.clients != NULL && i < sv.maxclients; i++ ) {
		if ( svs.clients[i].state != CS_ACTIVE ) {
			continue;
		}
		rscl = RS_Client( i );
		RS_ChatEscape( svs.clients[i].name, name, sizeof( name ) );
		RS_LinePackAdd( &pack, cl, " [%i] %s: %s\n", i, name, rscl != NULL ? rscl->ip : "" );
	}
	RS_LinePackFlush( &pack );
}


/*
===============
RS_AdminHelp

legacy cmd_help(): every sub-command the account has the bit for, in the order
of the legacy if chain.
===============
*/
static void RS_AdminHelp( client_t *cl, const rs_admin_s *admin ) {
	int i;

	SV_SendServerCommand( cl, RS_ADMIN_HELP_HEADER );

	for ( i = 0; i < RS_ADMIN_COUNT; i++ ) {
		const rs_admin_entry_t *entry = &rs_admin_table[i];

		if ( entry->bit >= 0 && !( admin->access_bits & ( 1u << entry->bit ) ) ) {
			continue;
		}
		SV_SendServerCommand( cl, "print \"^5!admin %s%s\"", entry->name, entry->arghelp );
	}
}


/* ---- rights lookup and dispatch -------------------------------------------- */

/*
===============
RS_AdminAccessWork

Worker thread: the access bits of the user on this server (the lookup of the
legacy admin module getAccessIds(), now in the data layer).
===============
*/
static void RS_AdminAccessWork( rs_job_t *job ) {
	rs_admin_s	*admin = (rs_admin_s *)RS_JobData( job );
	rs_err_t	err;

	if ( !RS_DataAdminBits( admin->userid, admin->server_id, &admin->access_bits, &err ) ) {
		admin->lookup_failed = qtrue;
		Q_strncpyz( admin->error, err.text, sizeof( admin->error ) );
	}
}


static void RS_AdminDispatch( client_t *cl, const rs_admin_s *admin ) {
	const rs_admin_entry_t	*entry = NULL;
	int						i;

	// legacy order: the active account, then the sub-command
	if ( !( admin->access_bits & ( 1u << RS_ADMIN_ACTIVE_BIT ) ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_ACCOUNT_NOT_ACTIVE );
		return;
	}

	if ( admin->sub[0] == '\0' ) {
		SV_SendServerCommand( cl, RS_ADMIN_VERSION );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}

	for ( i = 0; i < RS_ADMIN_COUNT; i++ ) {
		if ( !Q_stricmp( admin->sub, rs_admin_table[i].name ) ) {
			entry = &rs_admin_table[i];
			break;
		}
	}
	if ( entry == NULL ) {
		SV_SendServerCommand( cl, RS_ADMIN_NOT_A_COMMAND );
		SV_SendServerCommand( cl, RS_ADMIN_VERSION );
		SV_SendServerCommand( cl, RS_ADMIN_USE_HELP );
		return;
	}

	if ( entry->bit >= 0 && !( admin->access_bits & ( 1u << entry->bit ) ) ) {
		SV_SendServerCommand( cl, RS_ADMIN_DENIAL );
		return;
	}

	entry->handler( cl, admin );
}


static void RS_AdminAccessDone( rs_job_t *job ) {
	rs_admin_s	*admin = (rs_admin_s *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( admin->lookup_failed ) {
		Com_Printf( "^1RecordSystem: !admin access lookup failed: %s^7\n", admin->error );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	if ( cl == NULL || cl->state < CS_CONNECTED ) {
		return;
	}

	RS_AdminDispatch( cl, admin );
}


/*
===============
RS_CmdAdmin

!admin <sub> [args]
===============
*/
void RS_CmdAdmin( client_t *cl, int firstArg ) {
	const char		*argv[RS_CMDLIB_ARGS];
	rs_client_t		*rscl;
	rs_admin_s		*admin;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				i;

	if ( cl == NULL || clientNum < 0 ) {
		return;
	}

	rscl = RS_Client( clientNum );

	// legacy admin.c: a player without a login never reaches the rights lookup
	if ( rscl->userid == 0 ) {
		SV_SendServerCommand( cl, RS_ADMIN_NEED_LOGIN );
		RS_CommandFinished( clientNum );
		return;
	}

	admin = (rs_admin_s *)calloc( 1, sizeof( *admin ) );
	if ( admin == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	if ( argc > 0 ) {
		Q_strncpyz( admin->sub, argv[0], sizeof( admin->sub ) );
	}
	for ( i = 1; i < argc && admin->argc < RS_ADMIN_ARG_MAX; i++ ) {
		Q_strncpyz( admin->arg[admin->argc], argv[i], RS_CMDLIB_ARG_LEN );
		admin->argc++;
	}

	admin->userid = rscl->userid;
	admin->server_id = RS_ServerId();

	job = RS_JobNew( clientNum, RS_AdminAccessWork, RS_AdminAccessDone );
	if ( job == NULL ) {
		free( admin );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, admin, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
