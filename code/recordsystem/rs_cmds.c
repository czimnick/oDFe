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
// rs_cmds.c -- record system console and rcon commands
//
// The legacy proxy answered these from ConsoleCommand() of rs_cmds.c after it
// ran the rcon tokenizer.  Here they are ordinary engine commands, so the
// tokenizer state, the argv strings and the console redirection of the rcon
// are the engine's own.

#include "rs_local.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// legacy score_string[1024] of rs_server_iface.c
static char			rs_score_string[1024];
// legacy CMD_SilentConsole() remembered the previous rs_debug value
static int			rs_stfu_saved;

// a Com_Printf() longer than the rcon redirect buffer (1007 bytes) is cut off
// silently, which would break the score xml document, so it goes out in pieces
#define RS_XML_CHUNK_LEN	1000
#define RS_XML_MAX			( 32 * 1024 )


/*
===============
RS_ModPrintf

The legacy printed the web status lines through RS_ModPrintf(), which only
turned the colour 0 (invisible on the console) into 7.  No prefix, no extra
newline: external tools that parse these lines split them by hand.
===============
*/
static void RS_ModPrintf( const char *fmt, ... ) {
	char	input[1024];
	va_list	argptr;

	va_start( argptr, fmt );
	Q_vsnprintf( input, sizeof( input ), fmt, argptr );
	va_end( argptr );

	RS_ColorZeroToWhite( input );
	Com_Printf( "%s", input );
}


/*
===============
RS_SayText

One chat line to every player and the same text on the console.  rs_say and
the announcements of the HTTP backend (the answer of records/submit) go through
here, so a player sees the same text from both.
===============
*/
void RS_SayText( const char *text ) {
	if ( !strncmp( "ClientTimerStop:", text, 16 ) ) {
		Com_Printf( "^1-> ^2SV_SayPrint_f^7() ClientTimerStop: not allowed as the first word :P\n" );
	} else {
		SV_SendServerCommand( NULL, "chat \"%s\"", text );
		Com_Printf( "%s\n", text );
	}
}


/*
===============
RS_SayAnnouncement

One announcement line of the data side: what "rcon rs_say <line>" did with one
(quoted) argument, i.e. the text is cut to the 127 bytes of the rs_say buffer.
===============
*/
void RS_SayAnnouncement( const char *line ) {
	char text[128];

	Q_strncpyz( text, line, sizeof( text ) );
	RS_SayText( text );
}


/*
===============
RS_Say_f

rcon/console command used by the record daemon to talk to the players.
Same output as the legacy CMD_SayPrint().
===============
*/
static void RS_Say_f( void ) {
	int		argc;
	int		i;
	char	argv[128];
	char	text[128];

	argc = Cmd_Argc();
	if ( argc < 2 ) {
		Com_Printf( "usage: rs_say <text>\n" );
		return;
	}

	memset( text, '\0', sizeof( text ) );
	memset( argv, '\0', sizeof( argv ) );

	// concat all words into a single parameter
	Cmd_ArgvBuffer( 1, text, sizeof( text ) );
	for ( i = 2; i < argc; i++ ) {
		size_t used;

		Cmd_ArgvBuffer( i, argv, sizeof( argv ) );
		used = strlen( text );
		if ( used + 1 + strlen( argv ) >= sizeof( text ) ) {
			break;
		}
		Com_sprintf( text + used, sizeof( text ) - used, " %s", argv );
	}

	RS_SayText( text );
}


// a client number, an ammo count or a number of seconds
#define RS_ARG_MAX			9999
// a ban duration in minutes, one year
#define RS_ARG_MAX_MINUTES	525600

// legacy IsActive(): a client that is in the world, not only connected
static qboolean RS_ClientIsActive( int clientNum ) {
	if ( clientNum < 0 || clientNum >= sv.maxclients || svs.clients == NULL ) {
		return qfalse;
	}
	return ( svs.clients[clientNum].state == CS_ACTIVE ) ? qtrue : qfalse;
}


// the playerstate of a game client, NULL while the game is not running
static playerState_t *RS_ClientPlayerState( int clientNum ) {
	if ( sv.state != SS_GAME || sv.gameClients == NULL ) {
		return NULL;
	}
	if ( clientNum < 0 || clientNum >= sv.maxclients ) {
		return NULL;
	}
	return SV_GameClientNum( clientNum );
}


/*
===============
RS_PlayerList_f

legacy CMD_PlayerList()
===============
*/
static void RS_PlayerList_f( void ) {
	int			i;
	rs_client_t	*rscl;

	RS_Printf( "playerlist\n" );
	RS_Printf( "[clientnum] [userid] [team] name\n" );
	RS_Printf( "-------------------\n" );

	if ( svs.clients == NULL ) {
		return;
	}
	for ( i = 0; i < sv.maxclients; i++ ) {
		rscl = RS_Client( i );
		if ( rscl == NULL || svs.clients[i].state == CS_FREE ) {
			continue;
		}
		RS_Printf( "[%2i]        [%4i]   [%s] %s^7\n", i, rscl->userid,
			RS_ClientIsSpectator( i ) ? "spect" : "plays", rscl->name );
	}
}


/*
===============
RS_Help_f

legacy CMD_Help() without the module commands (there is no plugin ABI) and
without rs_banTimerReset (the demo timer hack is not ported)
===============
*/
static void RS_Help_f( void ) {
	RS_Printf( "version %s\n", Q3_VERSION );
	RS_Printf( "record commands: rs_status, rs_dbtest\n" );
	RS_Printf( "util commands: rs_infoplayers, rs_floodlimit, rs_floodMaxMuteTime, rs_floodKickFactor, rs_showforbmaps, rs_addforbmap, rs_removeforbmap, rs_stfu\n" );
	RS_Printf( "debug commands: rs_showinfostrings\n" );
	RS_Printf( "punishment commands: strip, rename, rs_kill, pl2spect, stall, rs_ban, rs_showBans\n" );
	RS_Printf( "cheats: give\n" );
	RS_Printf( "vars: rs_mode, rs_enable, rs_anticheat, rs_debug, rs_maxClientConnections\n" );
	RS_Printf( "vars: rs_data_backend, rs_api_url, rs_api_ca\n" );
	RS_Printf( "vars: rs_noFiremissile, rs_forcelogin, rs_forcelogin_allowspec\n" );
	RS_Printf( "vars: rs_noNewConnect\n" );
}


/*
===============
RS_Status_f

Prints the state of the data backend (its own lines, outage state), queue
depth, thread count and server id.
===============
*/
static void RS_Status_f( void ) {
	const char	*mode;
	int			i;
	int			clients = 0;

	// engine state, not the record system flag: a game denied connection never
	// reaches CS_CONNECTED, so it cannot be counted here
	if ( svs.clients != NULL ) {
		for ( i = 0; i < sv.maxclients; i++ ) {
			if ( svs.clients[i].state >= CS_CONNECTED ) {
				clients++;
			}
		}
	}

	switch ( rs_cvars.mode != NULL ? rs_cvars.mode->integer : RS_MODE_RUN ) {
		case RS_MODE_RUN:		mode = "Run"; break;
		case RS_MODE_FREESTYLE:	mode = "Freestyle"; break;
		case RS_MODE_FUN:		mode = "Fun"; break;
		default:				mode = "^1UNKNOWN^7"; break;
	}

	Com_Printf( "RecordSystem status:\n" );
	Com_Printf( "  enabled   : %s\n", RS_Enabled() ? "yes" : "no" );
	Com_Printf( "  server id : %i\n", RS_ServerId() );
	// the lines of the backend: its state, whether it is in an outage
	RS_DataStatusPrint();
	Com_Printf( "  jobs     : %i queued, %i threads\n", RS_JobsQueued(), RS_JobsThreadCount() );
	{
		rs_record_queue_stats_t records;

		RS_RecordStats( &records );
		Com_Printf( "  records   : %i queued, %i dropped, %i delivered, %i rejected, %i retries\n",
			records.queued, records.dropped, records.delivered, records.rejected, records.retries );
	}
	Com_Printf( "  clients   : %i connected\n", clients );
	Com_Printf( "  anticheat : %s\n", ( rs_cvars.anticheat->integer ) ? "^2active^7" : "^1NOT active^7" );
	Com_Printf( "  forcelogin: %s\n", ( rs_cvars.forcelogin->integer ) ? "^2active^7" : "^1NOT active^7" );
	Com_Printf( "  rs_mode   : %s\n", mode );
}


static void RS_PingTestWork( rs_job_t *job ) {
	char		version[128];
	rs_err_t	err;

	if ( !RS_DataPing( version, sizeof( version ), &err ) ) {
		RS_JobPrintf( job, "^1rs_dbtest: query failed: %s^7", err.text );
		return;
	}

	if ( version[0] != '\0' ) {
		RS_JobPrintf( job, "rs_dbtest: %s = %s", RS_DataPingLabel(), version );
	} else {
		RS_JobPrintf( job, "^1rs_dbtest: no result^7" );
	}
}


/*
===============
RS_PingTest_f

Submits a ping job of the data backend; the default completion prints the result on
the main thread.
===============
*/
static void RS_PingTest_f( void ) {
	rs_job_t *job;

	job = RS_JobNew( -1, RS_PingTestWork, NULL );
	if ( job == NULL ) {
		Com_Printf( "^1rs_dbtest: out of memory^7\n" );
		return;
	}

	if ( !RS_JobSubmit( job ) ) {
		Com_Printf( "^1rs_dbtest: job queue is full or the worker pool is stopped^7\n" );
	}
}


static void RS_ShowInfoStrings_f( void ) {
	const client_t	*cl;
	int				i;

	if ( sv.state == SS_DEAD ) {
		return;
	}

	for ( i = 0; i < MAX_CONFIGSTRINGS; i++ ) {
		const char *cs = sv.configstrings[i];

		if ( cs == NULL || cs[0] == '\0' ) {
			continue;
		}
		RS_Printf( "CONFIGSTRING[%d]: %s", i, cs );
		RS_Printf( "\n\n" );
	}

	if ( svs.clients == NULL ) {
		return;
	}
	for ( i = 0; i < sv.maxclients; i++ ) {
		cl = svs.clients + i;
		if ( cl->state == CS_FREE ) {
			continue;
		}
		RS_Printf( "USERINFO[%d]: %s\n\n", i, cl->userinfo );
	}
}


/*
===============
RS_SilentConsole_f

legacy CMD_SilentConsole(): toggles rs_debug between 0 and the saved value
===============
*/
static void RS_SilentConsole_f( void ) {
	if ( rs_stfu_saved ) {
		RS_Printf( "The record system is now verbose again.\n" );
		Cvar_Set( "rs_debug", va( "%i", rs_stfu_saved ) );
		rs_stfu_saved = 0;
		return;
	}

	rs_stfu_saved = rs_cvars.debug->integer;
	Cvar_Set( "rs_debug", "0" );
	RS_Printf( "The record system is now muted,\n" );
}


//=========================================================================
// the custom "score" rcon command
//=========================================================================

/*
===============
RS_ScoreCapture

Hook of SV_GameSendServerCommand: the defrag module answers the "score" client
command with one "scores ..." server command.  The legacy proxy copied it out
of the G_SEND_SERVER_COMMAND trap, this is the same text.
===============
*/
void RS_ScoreCapture( const char *text ) {
	if ( text == NULL || strncmp( text, "scores ", 7 ) != 0 ) {
		return;
	}
	Q_strncpyz( rs_score_string, text, sizeof( rs_score_string ) );
}


static void RS_ScorePhysic( char *out, int outSize ) {
	int promode = Cvar_VariableIntegerValue( "df_promode" );
	int mode = Cvar_VariableIntegerValue( "defrag_mode" );

	if ( mode > 0 ) {
		Com_sprintf( out, outSize, "%s.%i", promode ? "cpm" : "vq3", mode );
	} else {
		Com_sprintf( out, outSize, "%s", promode ? "cpm" : "vq3" );
	}
}


/*
===============
RS_XmlEscape

libxml2 xmlTextWriterWriteElement() escaped the markup characters, so a
hostname or a nick with '&' or '<' cannot break the document.
===============
*/
static void RS_XmlEscape( char *out, int outSize, const char *text ) {
	int len = 0;

	while ( *text != '\0' && len < outSize - 1 ) {
		const char	*rep = NULL;
		int			i;

		switch ( *text ) {
			case '&': rep = "&amp;"; break;
			case '<': rep = "&lt;"; break;
			case '>': rep = "&gt;"; break;
			default: break;
		}
		if ( rep == NULL ) {
			out[len++] = *text++;
			continue;
		}
		for ( i = 0; rep[i] != '\0' && len < outSize - 1; i++ ) {
			out[len++] = rep[i];
		}
		text++;
	}
	out[len] = '\0';
}


// the document is assembled before it is printed: the colour mapping and the
// chunking of one document need the whole text, and a document that does not
// fit is reported instead of being cut in the middle of an element
static char		rs_score_xml[RS_XML_MAX];
static int		rs_score_xml_len;
static qboolean	rs_score_xml_full;


static void RS_XmlAppend( const char *fmt, ... ) {
	va_list	argptr;
	int		room;
	int		len;

	if ( rs_score_xml_full ) {
		return;
	}
	room = (int)sizeof( rs_score_xml ) - rs_score_xml_len;
	va_start( argptr, fmt );
	len = Q_vsnprintf( rs_score_xml + rs_score_xml_len, room, fmt, argptr );
	va_end( argptr );
	if ( len < 0 || len >= room ) {
		rs_score_xml_full = qtrue;
		return;
	}
	rs_score_xml_len += len;
}


static void RS_XmlAppendText( const char *text ) {
	char escaped[BIG_INFO_STRING];

	RS_XmlEscape( escaped, sizeof( escaped ), text );
	RS_XmlAppend( "%s", escaped );
}


/*
===============
RS_ScoreXmlPrint

Writes the assembled document.  The legacy ran it through RS_ModPrintf(),
which mapped ^0 to ^7 over the whole document, hostname colours included.  A
single Com_Printf() that does not fit the rcon redirect buffer is truncated by
Q_strcat(), so the text goes out in pieces that always fit; the chunks are cut
after the mapping, which keeps a colour sequence in one piece.
===============
*/
static void RS_ScoreXmlPrint( void ) {
	int	start;

	if ( rs_score_xml_full ) {
		RS_Printf( "^1The score xml document does not fit into %i bytes, nothing is sent^7\n",
			(int)sizeof( rs_score_xml ) );
		return;
	}

	RS_ColorZeroToWhite( rs_score_xml );

	for ( start = 0; start < rs_score_xml_len; start += RS_XML_CHUNK_LEN ) {
		int len = rs_score_xml_len - start;

		if ( len > RS_XML_CHUNK_LEN ) {
			len = RS_XML_CHUNK_LEN;
		}
		Com_Printf( "%.*s", len, rs_score_xml + start );
	}
}


/*
===============
RS_ScoreXml

legacy CMD_WebstatusXml(): the same document, written by hand instead of
libxml2.  The legacy picked user_id = 0 for every player and wrote the
player_count element twice, both are kept: the output is compared byte by byte
by whatever consumes it.  xmlTextWriterStartDocument() ended the declaration
line with a newline, so the document is not one line.
===============
*/
static void RS_ScoreXml( void ) {
	char			mapname[256];
	char			hostname[256];
	const client_t	*cl;
	int				i;
	int				playerCount = 0;

	Q_strncpyz( mapname, Cvar_VariableString( "mapname" ), sizeof( mapname ) );
	Q_strncpyz( hostname, Cvar_VariableString( "sv_hostname" ), sizeof( hostname ) );

	if ( svs.clients != NULL ) {
		for ( i = 0; i < sv.maxclients; i++ ) {
			if ( svs.clients[i].state != CS_FREE ) {
				playerCount++;
			}
		}
	}

	rs_score_xml_len = 0;
	rs_score_xml_full = qfalse;

	RS_XmlAppend( "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" );
	RS_XmlAppend( "<serverstatus version=\"1\">" );
	RS_XmlAppend( "<server id=\"%i\">", RS_ServerId() );
	RS_XmlAppend( "<map>" );
	RS_XmlAppendText( mapname );
	RS_XmlAppend( "</map><hostname>" );
	RS_XmlAppendText( hostname );
	RS_XmlAppend( "</hostname>" );
	RS_XmlAppend( "<player_count>%i</player_count>", playerCount );
	RS_XmlAppend( "<player_max>%i</player_max>", sv_maxclients->integer );
	RS_XmlAppend( "<player_count>%i</player_count>", playerCount );
	RS_XmlAppend( "<defrag_version>%i</defrag_version>", Cvar_VariableIntegerValue( "defrag_vers" ) );
	RS_XmlAppend( "<score_string>" );
	RS_XmlAppendText( rs_score_string );
	RS_XmlAppend( "</score_string>" );
	RS_XmlAppend( "<defrag>" );
	RS_XmlAppend( "<df_promode>%i</df_promode>", Cvar_VariableIntegerValue( "df_promode" ) );
	RS_XmlAppend( "<df_ob_killobs>%i</df_ob_killobs>", Cvar_VariableIntegerValue( "df_ob_killobs" ) );
	RS_XmlAppend( "<df_mode>%i</df_mode>", Cvar_VariableIntegerValue( "df_mode" ) );
	RS_XmlAppend( "<df_gametype>%i</df_gametype>", Cvar_VariableIntegerValue( "df_gametype" ) );
	RS_XmlAppend( "</defrag>" );
	RS_XmlAppend( "<players>" );

	if ( svs.clients != NULL ) {
		for ( i = 0; i < sv.maxclients; i++ ) {
			cl = svs.clients + i;
			if ( cl->state == CS_FREE ) {
				continue;
			}
			RS_XmlAppend( "<player num=\"%i\">", i );
			RS_XmlAppend( "<user_id>0</user_id>" );
			// the stock engine's userinfo "ip" carries the port, this one is
			// the bare host that the blacklist and the temp bans use
			RS_XmlAppend( "<ip>" );
			RS_XmlAppendText( Info_ValueForKey( cl->userinfo, "ip" ) );
			RS_XmlAppend( "</ip><name>" );
			RS_XmlAppendText( cl->name );
			RS_XmlAppend( "</name><df_name>" );
			RS_XmlAppendText( Info_ValueForKey( cl->userinfo, "df_name" ) );
			RS_XmlAppend( "</df_name>" );
			RS_XmlAppend( "<ping>%i</ping>", cl->ping );
			RS_XmlAppend( "</player>" );
		}
	}

	RS_XmlAppend( "</players>" );
	RS_XmlAppend( "</server>" );
	RS_XmlAppend( "</serverstatus>\n" );

	RS_ScoreXmlPrint();
}


/*
===============
RS_Score_f

The legacy answered the rcon "score" with three header lines, one identity
block per connected client and the scores line of the module, in that order,
and ran the module command before it dispatched to the xml document.  The
module is asked first here as well: asking client 0 for its score is what
produces the "scores ..." line the xml document carries.  An empty
<score_string> means the module did not answer (no slot 0, or a game that
knows no "score" command).
===============
*/
static void RS_Score_f( void ) {
	char		physic[16];
	char		mapname[256];
	char		hostname[256];
	const char	*ip;
	rs_client_t	*rscl;
	qboolean	xml;
	int			i;

	// read the argument before the module command runs: RS_GameClientCommand()
	// tokenizes its text and that replaces the argv of this command
	xml = ( Cmd_Argc() > 1 && !Q_stricmpn( Cmd_Argv( 1 ), "xml", 3 ) ) ? qtrue : qfalse;

	rs_score_string[0] = '\0';
	RS_GameClientCommand( 0, "score" );

	if ( xml ) {
		RS_ScoreXml();
		return;
	}

	Q_strncpyz( mapname, Cvar_VariableString( "mapname" ), sizeof( mapname ) );
	Q_strncpyz( hostname, Cvar_VariableString( "sv_hostname" ), sizeof( hostname ) );
	RS_ScorePhysic( physic, sizeof( physic ) );

	RS_ModPrintf( "map: %s\n", mapname );
	RS_ModPrintf( "hostname: %s\n", hostname );
	RS_ModPrintf( "defrag: %s\n", physic );

	if ( svs.clients != NULL ) {
		for ( i = 0; i < sv.maxclients; i++ ) {
			if ( svs.clients[i].state == CS_FREE ) {
				continue;
			}
			rscl = RS_Client( i );
			ip = Info_ValueForKey( svs.clients[i].userinfo, "ip" );
			RS_ModPrintf( "<player><ip>%s</ip><num>%i</num><uid>%i</uid><nick>%s</nick></player>\n",
				ip, i, rscl != NULL ? rscl->userid : 0, svs.clients[i].name );
		}
	}
	RS_ModPrintf( "%s\n", rs_score_string );
}


//=========================================================================
// commands that modify a player
//=========================================================================

/*
===============
RS_GiveWeapon / RS_GiveItem / RS_PlayerStrip

The legacy wrote straight into the playerstate of the game client, this is
SV_GameClientNum() now.  Same stats and same messages.
===============
*/
static void RS_GiveWeapon( int clientNum, const char *weapon, int ammo ) {
	playerState_t	*ps = RS_ClientPlayerState( clientNum );
	int				weaponBit;

	if ( ps == NULL || !RS_ClientIsActive( clientNum ) ) {
		RS_Printf( "Selected client is not active\n" );
		return;
	}

	if ( !strcmp( "sg", weapon ) ) {
		weaponBit = WP_SHOTGUN;
	} else if ( !strcmp( "gl", weapon ) ) {
		weaponBit = WP_GRENADE_LAUNCHER;
	} else if ( !strcmp( "rl", weapon ) ) {
		weaponBit = WP_ROCKET_LAUNCHER;
	} else if ( !strcmp( "lg", weapon ) ) {
		weaponBit = WP_LIGHTNING;
	} else if ( !strcmp( "rg", weapon ) ) {
		weaponBit = WP_RAILGUN;
	} else if ( !strcmp( "pg", weapon ) ) {
		weaponBit = WP_PLASMAGUN;
	} else if ( !strcmp( "hook", weapon ) ) {
		weaponBit = WP_GRAPPLING_HOOK;
	} else if ( !strcmp( "bfg", weapon ) ) {
		weaponBit = WP_BFG;
	} else {
		RS_Printf( "No valid weapon specified\n" );
		return;
	}

	ps->stats[STAT_WEAPONS] |= 1 << weaponBit;
	// the hook has no ammo of its own
	if ( weaponBit != WP_GRAPPLING_HOOK ) {
		ps->ammo[weaponBit] = ammo;
	}

	RS_Printf( "Gave %s^7(%i) a %s with %i ammo.\n", svs.clients[clientNum].name, clientNum, weapon, ammo );
}


static void RS_GiveItem( int clientNum, const char *item ) {
	playerState_t	*ps = RS_ClientPlayerState( clientNum );
	const int		huge = 0x70000000;	// 23 days, as in the legacy

	if ( ps == NULL || !RS_ClientIsActive( clientNum ) ) {
		RS_Printf( "Selected client is not active\n" );
		return;
	}

	if ( !strcmp( "quad", item ) ) {
		ps->powerups[PW_QUAD] = huge;
	} else if ( !strcmp( "suid", item ) ) {
		ps->powerups[PW_BATTLESUIT] = huge;
	} else if ( !strcmp( "haste", item ) ) {
		ps->powerups[PW_HASTE] = huge;
	} else if ( !strcmp( "invis", item ) ) {
		ps->powerups[PW_INVIS] = huge;
	} else if ( !strcmp( "regen", item ) ) {
		ps->powerups[PW_REGEN] = huge;
	} else if ( !strcmp( "flight", item ) ) {
		ps->powerups[PW_FLIGHT] = huge;
	} else {
		RS_Printf( "No valid item specified\n" );
		return;
	}

	RS_Printf( "Gave %s^7(%i) a %s.\n", svs.clients[clientNum].name, clientNum, item );
}


static void RS_PlayerStrip( int clientNum ) {
	playerState_t	*ps = RS_ClientPlayerState( clientNum );

	if ( ps == NULL || !RS_ClientIsActive( clientNum ) ) {
		RS_Printf( "Selected client is not active\n" );
		return;
	}

	ps->weapon = WP_GAUNTLET;				// the player should notice
	ps->stats[STAT_WEAPONS] = 0;			// all weapons, ammo stays
	memset( ps->ammo, 0, sizeof( ps->ammo ) );

	RS_Printf( "Stripped %s^7(%i) of all weapons and ammo.\n", svs.clients[clientNum].name, clientNum );
}


/*
===============
RS_KillPlayer

legacy RS_KillPlayer(): run the game "kill" client command for this client
===============
*/
static void RS_KillPlayer( int clientNum ) {
	RS_GameClientCommand( clientNum, "kill" );
}


/*
===============
RS_TestRecord_f

rs_testrecord <clientNum> <mstime> [count]: test hook of the end-to-end suites.  Feeds
count (default 1) ClientTimerStop lines of the current map, mstime, mstime - 1, ..., through
the parser the output of the game module goes through, so a test can produce hundreds of
records without playing hundreds of runs (the record queue overflow test).  The command only
exists when the server was started with +set rs_test_commands 1 (CVAR_INIT: the command line
only, rcon cannot switch it on).
===============
*/
static void RS_TestRecord_f( void ) {
	char	line[256];
	int		clientNum;
	int		mstime;
	int		count;
	int		i;

	if ( Cmd_Argc() < 3 ) {
		Com_Printf( "usage: rs_testrecord <clientNum> <mstime> [count]\n" );
		return;
	}

	clientNum = atoi( Cmd_Argv( 1 ) );
	mstime = atoi( Cmd_Argv( 2 ) );
	count = Cmd_Argc() > 3 ? atoi( Cmd_Argv( 3 ) ) : 1;
	if ( count < 1 || count > 1000 || mstime - count < 1 ) {
		Com_Printf( "rs_testrecord: count must be 1..1000 and below mstime\n" );
		return;
	}

	for ( i = 0; i < count; i++ ) {
		Com_sprintf( line, sizeof( line ), "ClientTimerStop: %i %i \"%s\" \"testrunner\" 0 0 0 0 0 19112 2026-01-01",
			clientNum, mstime - i, Cvar_VariableString( "mapname" ) );
		RS_GamePrint( line );
	}
	// an rcon command that prints nothing gets no reply, and rcon.py then sends it again
	Com_Printf( "rs_testrecord: fed %i record line(s)\n", count );
}


/*
===============
RS_Pl2Team

legacy RS_Pl2Team(): run the game "team <name>" client command
===============
*/
static void RS_Pl2Team( const char *team, int clientNum ) {
	RS_GameClientCommand( clientNum, va( "team %s", team ) );
}


static void RS_Give_f( void ) {
	const char	*usage = "Usage: give <PlayerId> <sg|gl|rl|lg|rg|pg|hook|bfg> [ammo] [quad|suid|haste|invis|regen|flight] \n";
	int			ammo = 200;		// default is full ammo
	int			clientNum;
	int			argc = Cmd_Argc();

	if ( rs_cvars.mode->integer != RS_MODE_FUN ) {
		RS_Printf( "This command is only allowed in fun mode\n" );
		return;
	}
	if ( argc < 3 || argc > 5 ) {
		RS_Printf( "Wrong parameter count\n" );
		RS_Printf( "%s", usage );
		return;
	}

	if ( !RS_ParseInt( Cmd_Argv( 1 ), 0, RS_ARG_MAX, &clientNum ) ) {
		RS_Printf( "PlayerId is not a number\n" );
		RS_Printf( "%s", usage );
		return;
	}

	if ( argc >= 4 ) {
		const char *arg3 = Cmd_Argv( 3 );

		if ( RS_ParseInt( arg3, 0, RS_ARG_MAX, &ammo ) ) {
			// ammo count
		} else if ( argc == 4 ) {
			RS_GiveItem( clientNum, arg3 );
		} else {
			// argument 3 has to be the ammo count when an item follows
			RS_Printf( "No valid ammo count specified\n" );
			RS_Printf( "%s", usage );
			return;
		}
	}
	if ( argc == 5 ) {
		RS_GiveItem( clientNum, Cmd_Argv( 4 ) );
	}

	RS_GiveWeapon( clientNum, Cmd_Argv( 2 ), ammo );
}


static void RS_Strip_f( void ) {
	const char	*usage = "Usage: strip <PlayerId>\n";
	int			clientNum;

	if ( !RS_ParseInt( Cmd_Argv( 1 ), 0, RS_ARG_MAX, &clientNum ) ) {
		RS_Printf( "PlayerId is not a number\n" );
		RS_Printf( "%s", usage );
		return;
	}
	RS_PlayerStrip( clientNum );
}


static void RS_Kill_f( void ) {
	const char	*usage = "Usage: rs_kill <userid>\n";
	int			clientNum;

	if ( Cmd_Argc() != 2 ) {
		RS_Printf( "Wrong parameter count\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ParseInt( Cmd_Argv( 1 ), 0, RS_ARG_MAX, &clientNum ) ) {
		RS_Printf( "Userid must be a number\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ClientIsActive( clientNum ) ) {
		RS_Printf( "Client not Active\n" );
		return;
	}
	RS_KillPlayer( clientNum );
}


static void RS_Stall_f( void ) {
	const char	*usage = "Usage: stall <userid> <seconds>\n";
	int			clientNum;
	int			seconds;

	if ( Cmd_Argc() != 3 ) {
		RS_Printf( "Wrong parameter count\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ParseInt( Cmd_Argv( 1 ), 0, RS_ARG_MAX, &clientNum ) ) {
		RS_Printf( "Userid must be a number\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ParseInt( Cmd_Argv( 2 ), 0, RS_ARG_MAX, &seconds ) ) {
		RS_Printf( "Seconds must be a number\n" );
		RS_Printf( "%s", usage );
		return;
	}
	RS_StallClient( clientNum, seconds );
}


static void RS_Rename_f( void ) {
	const char	*usage = "Usage: rename <userid> <new name>\n";
	int			clientNum;

	if ( Cmd_Argc() != 3 ) {
		RS_Printf( "Wrong parameter count\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ParseInt( Cmd_Argv( 1 ), 0, RS_ARG_MAX, &clientNum ) ) {
		RS_Printf( "Userid must be a number\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ClientIsActive( clientNum ) ) {
		RS_Printf( "Client not Active\n" );
		return;
	}
	RS_RenameClient( clientNum, Cmd_Argv( 2 ) );
}


static void RS_Pl2Spect_f( void ) {
	const char	*usage = "Usage: pl2spect <userid>\n";
	int			clientNum;

	if ( Cmd_Argc() != 2 ) {
		RS_Printf( "Wrong parameter count\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ParseInt( Cmd_Argv( 1 ), 0, RS_ARG_MAX, &clientNum ) ) {
		RS_Printf( "Userid must be a number\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ClientIsActive( clientNum ) ) {
		RS_Printf( "Client not Active\n" );
		return;
	}
	RS_Pl2Team( "spectator", clientNum );
}


static void RS_Ban_f( void ) {
	const char	*usage = "Usage: kickban <userid> <duration in minutes>\n";
	rs_client_t	*rscl;
	int			clientNum;
	int			duration;

	if ( Cmd_Argc() != 3 ) {
		RS_Printf( "Wrong parameter count\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ParseInt( Cmd_Argv( 1 ), 0, RS_ARG_MAX, &clientNum ) ) {
		RS_Printf( "Userid must be a number\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ParseInt( Cmd_Argv( 2 ), 0, RS_ARG_MAX_MINUTES, &duration ) ) {
		RS_Printf( "Duration must be a number\n" );
		RS_Printf( "%s", usage );
		return;
	}
	if ( !RS_ClientIsActive( clientNum ) ) {
		RS_Printf( "Client not Active\n" );
		return;
	}

	rscl = RS_Client( clientNum );
	RS_TempBanAdd( rscl->ip, (time_t)duration * 60 );
	SV_DropClient( svs.clients + clientNum, "^7was kicked by serveradmin." );
	RS_Printf( "[%i] was kickbanned by serveradmin.\n", clientNum );
}


static void RS_ShowBans_f( void ) {
	if ( Cmd_Argc() != 1 ) {
		RS_Printf( "Wrong parameter count\n" );
		RS_Printf( "Usage: rs_showBans\n" );
		return;
	}
	RS_TempBansPrint();
}


//=========================================================================
// forbidden maps and blacklist commands
//=========================================================================

static void RS_AddForbMap_f( void ) {
	char		mapname[256];
	char		timeChunk1[32];
	char		timeChunk2[32];
	char		timeout[64];
	int			argc = Cmd_Argc();

	if ( argc < 3 || argc > 4 ) {
		RS_Printf( "usage: rs_addforbmap <mapname> YYYY-MM-DD [HH:MM[:SS]\n" );
		RS_Printf( "example: rs_addforbmap st1 2010-04-15 23:04:55\n" );
		RS_Printf( "example: rs_addforbmap test_bigbox 2019-11-27\n" );
		return;
	}

	Q_strncpyz( mapname, Cmd_Argv( 1 ), sizeof( mapname ) );
	Q_strncpyz( timeChunk1, Cmd_Argv( 2 ), sizeof( timeChunk1 ) );
	if ( argc == 4 ) {
		Q_strncpyz( timeChunk2, Cmd_Argv( 3 ), sizeof( timeChunk2 ) );
		Com_sprintf( timeout, sizeof( timeout ), "%s %s", timeChunk1, timeChunk2 );
	} else {
		Q_strncpyz( timeout, timeChunk1, sizeof( timeout ) );
	}

	RS_ForbiddenMapAdd( mapname, timeout );
	RS_ForbiddenMapsSave();
}


static void RS_RemoveForbMap_f( void ) {
	char mapname[256];

	if ( Cmd_Argc() != 2 ) {
		RS_Printf( "usage: rs_removeforbmap <mapname>\n" );
		return;
	}
	Q_strncpyz( mapname, Cmd_Argv( 1 ), sizeof( mapname ) );
	RS_ForbiddenMapRemove( mapname );
	RS_ForbiddenMapsSave();
}


static void RS_BlacklistEntry_f( void ) {
	char entry[256];

	if ( Cmd_Argc() != 2 ) {
		RS_Printf( "usage: rs_blacklist_%s <entry>\n", Cmd_Argv( 0 ) + 13 );
		return;
	}
	Q_strncpyz( entry, Cmd_Argv( 1 ), sizeof( entry ) );

	if ( !Q_stricmp( Cmd_Argv( 0 ), "rs_blacklist_add" ) ) {
		RS_BlacklistAddCommand( entry );
	} else if ( !Q_stricmp( Cmd_Argv( 0 ), "rs_blacklist_remove" ) ) {
		RS_BlacklistRemoveCommand( entry );
	} else {
		RS_BlacklistCheckCommand( entry );
	}
}


void RS_CommandsInit( void ) {
	Cmd_AddCommand( "rs_say", RS_Say_f );
	Cmd_AddCommand( "rs_status", RS_Status_f );
	Cmd_AddCommand( "rs_dbtest", RS_PingTest_f );
	if ( Cvar_Get( "rs_test_commands", "0", CVAR_INIT )->integer ) {
		Cmd_AddCommand( "rs_testrecord", RS_TestRecord_f );
	}

	Cmd_AddCommand( "rs_infoplayers", RS_PlayerList_f );
	Cmd_AddCommand( "rs_help", RS_Help_f );
	Cmd_AddCommand( "rs_showinfostrings", RS_ShowInfoStrings_f );
	Cmd_AddCommand( "rs_stfu", RS_SilentConsole_f );

	Cmd_AddCommand( "score", RS_Score_f );

	Cmd_AddCommand( "give", RS_Give_f );
	Cmd_AddCommand( "strip", RS_Strip_f );
	Cmd_AddCommand( "rs_kill", RS_Kill_f );
	Cmd_AddCommand( "stall", RS_Stall_f );
	Cmd_AddCommand( "rename", RS_Rename_f );
	Cmd_AddCommand( "pl2spect", RS_Pl2Spect_f );
	Cmd_AddCommand( "rs_ban", RS_Ban_f );
	Cmd_AddCommand( "rs_showbans", RS_ShowBans_f );

	Cmd_AddCommand( "rs_addforbmap", RS_AddForbMap_f );
	Cmd_AddCommand( "rs_removeforbmap", RS_RemoveForbMap_f );
	Cmd_AddCommand( "rs_showforbmaps", RS_ForbiddenMapsPrint );

	Cmd_AddCommand( "rs_blacklist_import", RS_BlacklistImportCommand );
	Cmd_AddCommand( "rs_blacklist_export", RS_BlacklistExportCommand );
	Cmd_AddCommand( "rs_blacklist_show", RS_BlacklistShowCommand );
	Cmd_AddCommand( "rs_blacklist_add", RS_BlacklistEntry_f );
	Cmd_AddCommand( "rs_blacklist_remove", RS_BlacklistEntry_f );
	Cmd_AddCommand( "rs_blacklist_check", RS_BlacklistEntry_f );
}

#endif // USE_RECORDSYSTEM && DEDICATED
