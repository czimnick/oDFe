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
// rs_chat.c -- client command dispatcher for the built-in "!cmd" commands

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <time.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

#define RS_FLOOD_SECONDS	2		// legacy floodtime = time(0) + 2

// legacy ModuleFindCommand flood reply
#define RS_COMMAND_FLOOD_REPLY		"print \"" RS_PRINT_PREFIX " Command flood protection: You are too fast.\n\""
// rs_enable was switched on at runtime, but the worker pool was never created
#define RS_COMMAND_NOT_RUNNING_REPLY	"print \"" RS_PRINT_PREFIX " Record system is not running on this server.\n\""

// Legacy ModuleInfo strings of the proxy's "!help" (rs_modules.c M_CMD_help).
#define RS_HELP_AUTHOR_Q3DF	"^1c^2h^3i^4c^5k^6e^7n"

// One table entry per legacy module.  The legacy proxy matched every command
// in the same list, so "login"/"!login" and "logout"/"!logout" were reachable
// as chat command and as plain client command.  Everything else is chat only.
static const rs_cmd_t rs_cmd_table[] = {
	{ "version",	RS_CmdVersion,	0,
		RS_HELP_AUTHOR_Q3DF, "print version of module interface", "!version" },
	{ "me",	RS_CmdMe,	RS_CMD_DIRECT,
		"^1<^7hk^1>^7", "irc style /me action", "usage: /me <text>" },
	{ "who",	RS_CmdWho,	0,
		"praet", "print logged in users", "!who [serverid] [startat##] [show]" },
	{ "servers",	RS_CmdServers,	0,
		"^1c^2h^3i^4c^5k^6e^7n / praet", "www.q3df.org", "usage: !servers [id] [show]" },
	{ "mapinfo",	RS_CmdMapInfo,	0,
		"praet / Pan-", "www.q3df.org / q3a.ath.cx", "usage: !mapinfo [map] [show]" },
	{ "find",	RS_CmdMapFind,	0,
		"praet / Pan-", "www.q3df.org / q3a.ath.cx", "usage: !find <map>|<+features>|<-features> [random] [page#] [help] [show]" },
	{ "recent",	RS_CmdRecent,	0,
		"praet / Pan-", "www.q3df.org / q3a.ath.cx", "usage: !recent [show]" },
	{ "ratemap",	RS_CmdRateMap,	0,
		"^1c^2h^3i^4c^5k^6e^7n / Pan-", "www.q3df.org / q3a.ath.cx", "usage: !ratemap [skill | rate] <number>" },
	{ "random",	RS_CmdRandom,	0,
		"^1c^2h^3i^4c^5k^6e^7n / praet", "www.q3df.org", "usage: !random [ctf] [count]" },
	{ "time",	RS_CmdTime,	0,
		RS_HELP_AUTHOR_Q3DF, "www.q3df.org", "usage: !time [nick] [map] [physic.mode]" },
	{ "mytime",	RS_CmdMyTime,	0,
		RS_HELP_AUTHOR_Q3DF, "www.q3df.org", "usage: !mytime [map] [physic.mode]" },
	{ "rank",	RS_CmdRank,	0,
		"^1c^2h^3i^4c^5k^6e^7n / praet", "www.q3df.org", "usage: !rank [number] [map] [physic.mode]" },
	{ "ranktime",	RS_CmdRankTime,	0,
		"praet / lovet", "www.q3df.org", "usage: !ranktime [time]" },
	{ "top",	RS_CmdTop,	0,
		"^1c^2h^3i^4c^5k^6e^7n / praet", "print top10 of given map/physic", "!top [map] [physic.mode] [startat##] [detail] [combined] [countries] [show]" },
	{ "rankings",	RS_CmdRankings,	0,
		"praet", "www.q3df.org", "usage: !rankings [physic.mode] [show]" },
	{ "popular",	RS_CmdPopular,	0,
		"praet", "www.q3df.org", "usage: !popular [map|player|country|mode] [last#] [alltime] [show]" },
	{ "user",	RS_CmdUser,	0,
		"praet", "www.q3df.org", "usage: !user <name> <action> [options..]" },
	{ "my",	RS_CmdMy,	0,
		"praet", "www.q3df.org", "usage: !my [action] [options..]" },
	{ "compare",	RS_CmdCompare,	0,
		"praet", "www.q3df.org", "usage: !compare <player1> [player2] [options..]" },
	{ "admin",	RS_CmdAdmin,	0,
		"^1<^7hk^1>^7", "www.q3df.org", "usage: !admin <sub-command> [arguments]" },
	{ "challenge",	RS_CmdChallenge,	0,
		"praet", "start a time-based challenge ", "!challenge" },
	{ "login",	RS_CmdLogin,	RS_CMD_SENSITIVE | RS_CMD_DIRECT,
		RS_HELP_AUTHOR_Q3DF, "www.q3df.org", "usage: !login (confirm the code on q3df.org; username/password only with rs_login_password 1)" },
	{ "logout",	RS_CmdLogout,	RS_CMD_DIRECT,
		RS_HELP_AUTHOR_Q3DF, "www.q3df.org", "usage: !logout" },
	{ "help",	RS_CmdHelp,	0,
		RS_HELP_AUTHOR_Q3DF, "print this or detail help of module", "!help cmd" },
};

#define RS_CMD_COUNT	( (int)( sizeof( rs_cmd_table ) / sizeof( rs_cmd_table[0] ) ) )


/*
===============
RS_CommandBusyReply

The legacy message for a command that could not be queued.
===============
*/
void RS_CommandBusyReply( client_t *cl ) {
	SV_SendServerCommand( cl, "print \"" RS_PRINT_PREFIX " Command system busy, try again.\n\"" );
}


const rs_cmd_t *RS_CmdFind( const char *name ) {
	int i;

	if ( name == NULL ) {
		return NULL;
	}
	if ( name[0] == '!' ) {
		name++;
	}

	for ( i = 0; i < RS_CMD_COUNT; i++ ) {
		if ( !Q_stricmp( rs_cmd_table[i].name, name ) ) {
			return &rs_cmd_table[i];
		}
	}
	return NULL;
}


const rs_cmd_t *RS_CmdTable( int *count ) {
	if ( count != NULL ) {
		*count = RS_CMD_COUNT;
	}
	return rs_cmd_table;
}


/*
===============
RS_ChatEchoCommand

The legacy print_user_cmd_to_chat(cl, 1) (modules/sdk/modules.c:17-29):

  chat "<player>^7:^2 !cmd args"

It rebuilt the line with sprintf(buff, "%s %s", buff, arg) into one buffer, so
the source and the destination overlapped.  The command name is part of the
echo, the arguments are escaped with the shared chat escape, and a sensitive
command can never be echoed: the table decides (login was only skipped by a
name prefix comparison in the legacy code).
===============
*/
void RS_ChatEchoCommand( client_t *cl, int firstArg ) {
	const rs_cmd_t	*cmd;
	char			line[1024];
	char			word[RS_CMDLIB_ARG_LEN];
	char			name[MAX_NAME_LENGTH];
	int				used = 0;
	int				i;

	if ( cl == NULL || firstArg < 1 ) {
		return;
	}

	cmd = RS_CmdFind( Cmd_Argv( firstArg - 1 ) );
	if ( cmd == NULL || ( cmd->flags & RS_CMD_SENSITIVE ) ) {
		return;
	}

	line[0] = '\0';
	// the command word is Cmd_Argv(firstArg - 1) ("!who"), then the arguments
	for ( i = firstArg - 1; i < Cmd_Argc() && used < (int)sizeof( line ) - 1; i++ ) {
		int len;

		RS_ChatEscape( Cmd_Argv( i ), word, sizeof( word ) );
		len = (int)strlen( word );
		if ( used + len + 2 > (int)sizeof( line ) ) {
			break;
		}
		line[used++] = ' ';
		memcpy( line + used, word, len + 1 );
		used += len;
	}

	RS_ChatEscape( cl->name, name, sizeof( name ) );
	SV_SendServerCommand( NULL, "chat \"%s^7:^2%s\"", name, line );
}


static const char *RS_SkipSpaces( const char *s ) {
	while ( *s == ' ' || *s == '\t' ) {
		s++;
	}
	return s;
}


static int RS_WordLength( const char *s ) {
	int len = 0;

	while ( s[len] != '\0' && s[len] != ' ' && s[len] != '\t' ) {
		len++;
	}
	return len;
}


static qboolean RS_WordIs( const char *word, int len, const char *name ) {
	return ( len == (int)strlen( name ) && !Q_stricmpn( word, name, len ) ) ? qtrue : qfalse;
}


/*
===============
RS_IsSensitiveCommand

Called from SV_ClientCommand before the command is tokenized, so it parses the
first words of the raw string instead of argv.  It has to recognize every form
that RS_ClientCommand accepts, otherwise a password ends up in the server log
with developer 1:

  say !login user pass
  say_team !login user pass
  say "!login user pass"
  login user pass
===============
*/
qboolean RS_IsSensitiveCommand( const char *s ) {
	const rs_cmd_t	*cmd;
	const char		*name;
	char			namebuf[64];
	int				len;

	if ( s == NULL ) {
		return qfalse;
	}

	s = RS_SkipSpaces( s );
	len = RS_WordLength( s );
	if ( len == 0 ) {
		return qfalse;
	}

	if ( RS_WordIs( s, len, "say" ) || RS_WordIs( s, len, "say_team" ) ) {
		name = RS_SkipSpaces( s + len );
		if ( *name == '"' ) {
			name++;
		}
		name = RS_SkipSpaces( name );
	} else {
		name = s;
	}

	if ( *name == '!' ) {
		name++;
	}
	len = RS_WordLength( name );
	if ( len <= 0 || len >= (int)sizeof( namebuf ) ) {
		return qfalse;
	}
	memcpy( namebuf, name, len );
	namebuf[len] = '\0';

	cmd = RS_CmdFind( namebuf );
	if ( cmd == NULL ) {
		return qfalse;
	}
	return ( cmd->flags & RS_CMD_SENSITIVE ) ? qtrue : qfalse;
}


/*
===============
RS_ClientCommand

Called from SV_ExecuteClientCommand after Cmd_TokenizeString, so the current
argv is the command we have to inspect.

  say !login user pass    chat command, the whole say is swallowed when it is
                          a known command so the password never reaches the
                          game or the players
  say "!login user pass"  the same line as the stock client chat box sends it,
                          one quoted token that has to be re-tokenized
  say login user pass     also a command: the bang is optional for
                          RS_CMD_DIRECT entries, like in the legacy proxy
  login user pass         direct client command, only for RS_CMD_DIRECT entries
  say hello               plain chat, passed through
  say !nosuchcmd          unknown chat command, passed through (the legacy
                          proxy answered with a "did you mean" suggestion)

Returns qtrue when the command was swallowed: SV_ExecuteClientCommand then
returns qtrue as well, which keeps the reliable command sequence in sync.
===============
*/
qboolean RS_ClientCommand( client_t *cl ) {
	const rs_cmd_t	*cmd;
	rs_client_t		*rscl;
	const char		*arg0;
	const char		*name;
	char			namebuf[64];
	char			line[MAX_STRING_CHARS];
	int				clientNum;
	int				firstArg;
	int				len;
	int				now;
	qboolean		chat;
	qboolean		bang;

	if ( cl == NULL || svs.clients == NULL ) {
		return qfalse;
	}

	clientNum = (int)( cl - svs.clients );
	rscl = RS_Client( clientNum );
	if ( rscl == NULL ) {
		return qfalse;
	}

	// legacy ClientCommand(): flood first, then the forbidden commands, then
	// the forbidden map votes.  A command that is swallowed here never reaches
	// the game, the same as in the proxy.
	if ( cl->state >= CS_PRIMED && sv.state == SS_GAME ) {
		if ( RS_SecurityFlood( cl ) ) {
			return qtrue;
		}
		if ( RS_SecurityForbiddenCommand( cl ) ) {
			return qtrue;
		}
		if ( RS_SecurityCallvoteForbiddenMap( cl ) ) {
			return qtrue;
		}
	}

	arg0 = Cmd_Argv( 0 );
	if ( !Q_stricmp( arg0, "say" ) || !Q_stricmp( arg0, "say_team" ) ) {
		// The command name is the first word of the first say argument.  The
		// console form sends it unquoted
		//
		//   say !login user pass
		//
		// and the stock client chat box sends the whole line as one token
		//
		//   say "!login user pass"
		//
		// which leaks the password if it is not re-tokenized here.
		const char *arg = Cmd_Argv( 1 );

		len = RS_WordLength( arg );
		if ( len <= 0 || len >= (int)sizeof( namebuf ) ) {
			return qfalse;
		}
		memcpy( namebuf, arg, len );
		namebuf[len] = '\0';

		bang = qfalse;
		name = namebuf;
		if ( name[0] == '!' ) {
			name++;
			bang = qtrue;
		}

		cmd = RS_CmdFind( name );
		if ( cmd == NULL ) {
			return qfalse;
		}
		// the legacy proxy accepted "say login ..." as well, everything else
		// is plain chat
		if ( !bang && !( cmd->flags & RS_CMD_DIRECT ) ) {
			return qfalse;
		}
		chat = qtrue;
	} else {
		name = arg0;
		cmd = RS_CmdFind( name );
		if ( cmd == NULL ) {
			return qfalse;
		}
		if ( !( cmd->flags & RS_CMD_DIRECT ) ) {
			return qfalse;
		}
		chat = qfalse;
	}

	// legacy GetPlayerByNum passed the command to the game for clients that
	// were not in the game yet; a sensitive command is swallowed instead so
	// the password can never reach the chat
	if ( cl->state < CS_PRIMED ) {
		return ( cmd->flags & RS_CMD_SENSITIVE ) ? qtrue : qfalse;
	}

	if ( !RS_Enabled() ) {
		// No worker pool, so the command can never run.  It is still swallowed:
		// a sensitive command must not reach the chat just because the record
		// system is switched off.
		if ( cmd->flags & RS_CMD_SENSITIVE ) {
			RS_CommandDBErrorReply( cl );
		}
		return qtrue;
	}

	if ( RS_JobsThreadCount() == 0 ) {
		// rs_enable was switched on at runtime after a start without a server
		// id, so the worker pool does not exist at all
		SV_SendServerCommand( cl, RS_COMMAND_NOT_RUNNING_REPLY );
		return qtrue;
	}

	// The legacy ModuleFindCommand semantics, per client: an in-flight command
	// got the flood reply, a command inside the two second window was dropped
	// silently and "busy" was only sent when the job could not be queued.
	if ( rscl->busy ) {
		SV_SendServerCommand( cl, RS_COMMAND_FLOOD_REPLY );
		return qtrue;
	}

	now = (int)time( NULL );
	if ( rscl->flood_until > now ) {
		return qtrue;
	}

	rscl->flood_until = now + RS_FLOOD_SECONDS;
	rscl->busy = qtrue;

	// the quoted form is re-tokenized only now: every path that passes the
	// command to the game still sees the original argv
	if ( chat && Cmd_Argc() == 2 ) {
		Q_strncpyz( line, Cmd_Argv( 1 ), sizeof( line ) );
		Cmd_TokenizeString( line );
		firstArg = 1;
	} else {
		firstArg = chat ? 2 : 1;
	}

	if ( rs_cvars.debug->integer ) {
		// a sensitive command must never put its arguments into the log
		Com_Printf( "RecordSystem: %s command '%s'%s\n", chat ? "chat" : "client", cmd->name,
			( cmd->flags & RS_CMD_SENSITIVE ) ? " (arguments hidden)" : "" );
	}
	cmd->handler( cl, firstArg );

	return qtrue;
}

#endif // USE_RECORDSYSTEM && DEDICATED
