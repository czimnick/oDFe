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
// rs_client.c -- per client slot record system state

#include "rs_local.h"
#include "rs_chat.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

rs_client_t	rs_clients[MAX_CLIENTS];

// Every state change that can invalidate a queued job gets a new generation.
// The counter is process wide and never reset, so a stale job can never match
// a reused slot.
static int	rs_client_gen_counter;

static int RS_ClientNextGen( void ) {
	rs_client_gen_counter++;
	if ( rs_client_gen_counter <= 0 ) {
		rs_client_gen_counter = 1;
	}
	return rs_client_gen_counter;
}


client_t *RS_ClientEngine( int clientNum ) {
	if ( svs.clients == NULL || clientNum < 0 || clientNum >= sv.maxclients ) {
		return NULL;
	}
	return svs.clients + clientNum;
}


int RS_ClientNum( client_t *cl ) {
	if ( cl == NULL || svs.clients == NULL ) {
		return -1;
	}
	if ( cl < svs.clients || cl >= svs.clients + sv.maxclients ) {
		return -1;
	}
	return (int)( cl - svs.clients );
}


static void RS_ClientRefresh( rs_client_t *cl, client_t *engineClient ) {
	Q_strncpyz( cl->name, engineClient->name, sizeof( cl->name ) );
	// the address without the port: bans and the blacklist are per host
	Q_strncpyz( cl->ip, NET_AdrToString( &engineClient->netchan.remoteAddress ), sizeof( cl->ip ) );
}


// legacy rs_client.h: 16 chars are max in the defrag scoreboard
#define RS_MAX_STRIP_NAME_LEN	16
#define RS_DEFAULT_NAME			"UnnamedDefragger"
#define RS_NAME_LEN			( MAX_NAME_LENGTH * 2 )


/*
===============
RS_NameHasInvalidColor

A colour is a caret and a digit, anything else after a caret is a broken
colour that the game would render as literal text.
===============
*/
static qboolean RS_NameHasInvalidColor( const char *text ) {
	while ( *text != '\0' ) {
		if ( *text == '^' ) {
			if ( text[1] >= '0' && text[1] <= '9' ) {
				text += 2;
				continue;
			}
			return qtrue;
		}
		text++;
	}
	return qfalse;
}


/*
===============
RS_NameStripInvalidColors

Drops every caret sequence that is not a colour, keeps proper colours.
===============
*/
static void RS_NameStripInvalidColors( char *dest, int destSize, const char *text ) {
	int len = 0;

	while ( *text != '\0' && len < destSize - 1 ) {
		if ( *text == '^' ) {
			if ( text[1] == '^' ) {
				// two carets are one literal caret
				text++;
				continue;
			}
			if ( text[1] >= '0' && text[1] <= '9' ) {
				dest[len++] = text[0];
				if ( len < destSize - 1 ) {
					dest[len++] = text[1];
				}
				text += 2;
				continue;
			}
			// broken colour, drop the caret and the character after it
			text++;
			if ( *text != '\0' ) {
				text++;
			}
			continue;
		}
		dest[len++] = *text++;
	}
	dest[len] = '\0';
}


/*
===============
RS_NameHasInvalidCharacter

The game cannot display bytes 0x01-0x10 (control characters) and crashes on
0xE0-0xFF, everything else is allowed.
===============
*/
static qboolean RS_NameHasInvalidCharacter( const char *text ) {
	while ( *text != '\0' ) {
		if ( (unsigned char)*text > 0x10 && (unsigned char)*text < 0xE0 ) {
			text++;
			continue;
		}
		return qtrue;
	}
	return qfalse;
}


/*
===============
RS_NameStripColors

legacy StripColors(): removes every caret pair, valid colour or not.
===============
*/
static void RS_NameStripColors( char *dest, int destSize, const char *text ) {
	int len = 0;

	while ( *text != '\0' && len < destSize - 1 ) {
		if ( *text == '^' ) {
			text++;
			if ( *text != '\0' ) {
				text++;
			}
			continue;
		}
		dest[len++] = *text++;
	}
	dest[len] = '\0';
}


/*
===============
RS_NameVisibleLength

Length of the name the player sees, i.e. without the colour sequences.
===============
*/
static int RS_NameVisibleLength( const char *text ) {
	int len = 0;

	while ( *text != '\0' ) {
		if ( Q_IsColorString( text ) ) {
			text += 2;
			continue;
		}
		len++;
		text++;
	}
	return len;
}


/*
===============
RS_Rename

legacy RS_RenamePlayer(): the userinfo name and df_name are rewritten, then
the game is told about the new userinfo.  notifyGame is qfalse at connect
time, where the game has not seen the client yet.  qfalse when the userinfo
has no room for the new name, which leaves the bad name in place.
===============
*/
static qboolean RS_Rename( int clientNum, const char *newname, qboolean notifyGame ) {
	char		userinfo[MAX_INFO_STRING];
	client_t	*cl;

	if ( clientNum < 0 || clientNum >= sv.maxclients || svs.clients == NULL ) {
		return qfalse;
	}
	cl = svs.clients + clientNum;

	RS_Printf( "Renaming Player [%i]\n", clientNum );
	RS_Printf( "old name: \"%s^7\"\n", Info_ValueForKey( cl->userinfo, "name" ) );
	RS_Printf( "new name: \"%s^7\"\n", newname );

	Q_strncpyz( userinfo, cl->userinfo, sizeof( userinfo ) );
	if ( !Info_SetValueForKey( userinfo, "name", newname ) ) {
		RS_Printf( "^1Cannot set the name of [%i]: the userinfo is full^7\n", clientNum );
		return qfalse;
	}
	Info_SetValueForKey( userinfo, "df_name", newname );
	SV_SetUserinfo( clientNum, userinfo );
	RS_ClientRefresh( RS_Client( clientNum ), cl );

	if ( notifyGame ) {
		VM_Call( gvm, 1, GAME_CLIENT_USERINFO_CHANGED, clientNum );
	}
	return qtrue;
}


qboolean RS_RenameClient( int clientNum, const char *newname ) {
	return RS_Rename( clientNum, newname, qtrue );
}


/*
===============
RS_ClientNameFix

The rules of RS_ClientNamePolicyApply() for a name that did not come from the
client's own userinfo: a broken colour sequence is stripped and a name above the
16 visible characters of the defrag scoreboard is cropped.  A name with a
character the game cannot render is refused, the policy's silent replacement
with RS_DEFAULT_NAME would hide the bad name from the admin who sent it.
===============
*/
qboolean RS_ClientNameFix( const char *name, char *out, int size ) {
	char		stripped[RS_NAME_LEN];
	char		cropName[RS_MAX_STRIP_NAME_LEN + 1];
	const char	*current;

	if ( name == NULL || out == NULL || size < 1 ) {
		return qfalse;
	}

	current = name;
	if ( RS_NameHasInvalidColor( current ) ) {
		RS_NameStripInvalidColors( stripped, sizeof( stripped ), current );
		current = stripped;
	}
	if ( RS_NameHasInvalidCharacter( current ) ) {
		return qfalse;
	}
	if ( RS_NameVisibleLength( current ) > RS_MAX_STRIP_NAME_LEN ) {
		RS_NameStripColors( cropName, sizeof( cropName ), current );
		cropName[RS_MAX_STRIP_NAME_LEN] = '\0';
		current = cropName;
	}
	if ( current[0] == '\0' ) {
		return qfalse;
	}

	Q_strncpyz( out, current, size );
	return qtrue;
}


/*
===============
RS_ClientNamePolicyApply

The legacy ClientUserinfoChanged() rules: broken colours are stripped, the
name is replaced when it carries characters the game cannot render, and the
visible length is cropped to the 16 chars the defrag scoreboard shows.
notifyGame is qfalse while the game has not seen the client.  qfalse when the
corrected name did not fit into the userinfo.
===============
*/
static qboolean RS_ClientNamePolicyApply( client_t *engineClient, qboolean notifyGame ) {
	char		stripped[RS_NAME_LEN];
	char		cropName[RS_MAX_STRIP_NAME_LEN + 1];
	const char	*name;
	const char	*current;
	int			clientNum;
	qboolean	changed = qfalse;

	clientNum = RS_ClientNum( engineClient );
	if ( clientNum < 0 ) {
		return qtrue;
	}

	name = Info_ValueForKey( engineClient->userinfo, "name" );
	current = name;

	if ( RS_NameHasInvalidColor( current ) ) {
		RS_NameStripInvalidColors( stripped, sizeof( stripped ), current );
		current = stripped;
		changed = qtrue;
	}

	if ( RS_NameHasInvalidCharacter( current ) ) {
		current = RS_DEFAULT_NAME;
		changed = qtrue;
	}

	if ( RS_NameVisibleLength( current ) > RS_MAX_STRIP_NAME_LEN ) {
		// legacy: the visible part is cropped and all colours are lost with it
		RS_NameStripColors( cropName, sizeof( cropName ), current );
		cropName[RS_MAX_STRIP_NAME_LEN] = '\0';
		current = cropName;
		changed = qtrue;
	}

	if ( !changed || !Q_stricmp( current, name ) ) {
		return qtrue;
	}

	return RS_Rename( clientNum, current, notifyGame );
}


// SV_UpdateUserinfo_f, before the game sees the new userinfo
qboolean RS_ClientNamePolicy( client_t *engineClient ) {
	return RS_ClientNamePolicyApply( engineClient, qfalse );
}


/*
===============
RS_ClientIsSpectator

legacy IsSpectator(): a defrag spectator either has PM_SPECTATOR or observes
another player through ps->clientNum.
===============
*/
qboolean RS_ClientIsSpectator( int clientNum ) {
	playerState_t *ps;

	if ( clientNum < 0 || clientNum >= sv.maxclients || svs.clients == NULL ) {
		return qfalse;
	}
	if ( sv.state != SS_GAME || sv.gameClients == NULL ) {
		return qfalse;
	}

	ps = SV_GameClientNum( clientNum );
	if ( ps->clientNum != clientNum ) {
		return qtrue;
	}
	return ( ps->pm_type == PM_SPECTATOR ) ? qtrue : qfalse;
}


/*
===============
RS_ClientsInit / RS_ClientsReset

Both run on the main thread.  Reset ends the current session: every slot
gets a new generation, which discards results of jobs that are still in
flight.  The login userid is dropped with the session, a new map keeps it.
===============
*/
void RS_ClientsInit( void ) {
	int i;

	memset( rs_clients, 0, sizeof( rs_clients ) );
	rs_client_gen_counter = 0;
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		rs_clients[i].gen = RS_ClientNextGen();
	}
}

void RS_ClientsReset( void ) {
	int i;

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		RS_ClientInvalidate( i );
	}
}


void RS_ClientInvalidate( int clientNum ) {
	rs_client_t *cl = RS_Client( clientNum );

	if ( cl == NULL ) {
		return;
	}
	RS_LoginCancel( clientNum );
	memset( cl, 0, sizeof( *cl ) );
	cl->gen = RS_ClientNextGen();
}


rs_client_t *RS_Client( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return NULL;
	}
	return &rs_clients[clientNum];
}


int RS_ClientGen( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return 0;
	}
	return rs_clients[clientNum].gen;
}


/*
===============
RS_CommandFinished

The chat command slot is free again: either the job completion ran or the
handler could not start a job.  Main thread only.
===============
*/
void RS_CommandFinished( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	rs_clients[clientNum].busy = qfalse;
}


/*
===============
RS_ClientConnect

Runs in SV_DirectConnect before the game sees the connection.  A new
connection always starts from a clean slot; the game deny path is free to
use the return value later.
===============
*/
const char *RS_ClientConnect( client_t *engineClient ) {
	int			clientNum = RS_ClientNum( engineClient );
	const char	*deny;
	rs_client_t	*cl;

	if ( clientNum < 0 ) {
		return NULL;
	}

	// a connection that replaces an old slot cancels a code of that slot
	RS_LoginCancel( clientNum );
	cl = &rs_clients[clientNum];
	memset( cl, 0, sizeof( *cl ) );
	cl->gen = RS_ClientNextGen();
	cl->connected = qtrue;
	RS_ClientRefresh( cl, engineClient );

	// the game has not seen this client yet, so the name is fixed in the
	// userinfo only, GAME_CLIENT_CONNECT then reads the cleaned up name
	if ( !RS_ClientNamePolicyApply( engineClient, qfalse ) ) {
		// a name the game cannot render and no room to replace it: deny the
		// connection instead of letting a broken name through
		RS_ClientInvalidate( clientNum );
		return "userinfo string length exceeded";
	}
	RS_ClientRefresh( cl, engineClient );

	deny = RS_SecurityConnect( engineClient );
	if ( deny != NULL ) {
		// not connected after all, do not keep a half filled slot
		RS_ClientInvalidate( clientNum );
	}
	return deny;
}


/*
===============
RS_ClientBegin

Runs in SV_ClientEnterWorld right after GAME_CLIENT_BEGIN.  The legacy
ClientBegin() sent the three admin messages, the vmMain hook stalled the
client for a second so the stale usercmd of the previous life could not move
it.
===============
*/
void RS_ClientBegin( client_t *engineClient ) {
	int			clientNum = RS_ClientNum( engineClient );
	rs_client_t	*cl;
	const char	*messages[3];
	int			i;

	if ( clientNum < 0 ) {
		return;
	}

	cl = &rs_clients[clientNum];
	cl->connected = qtrue;
	cl->active = qtrue;
	RS_ClientRefresh( cl, engineClient );

	messages[0] = rs_cvars.admin_message->string;
	messages[1] = rs_cvars.admin_message2->string;
	messages[2] = rs_cvars.admin_message3->string;
	for ( i = 0; i < 3; i++ ) {
		if ( messages[i][0] == '\0' ) {
			continue;
		}
		SV_SendServerCommand( engineClient, "chat \"%s %s\"", RS_PRINT_PREFIX, messages[i] );
	}

	RS_AntiCheatBegin( engineClient );
}


void RS_ClientDisconnect( client_t *engineClient ) {
	int			clientNum = RS_ClientNum( engineClient );
	rs_client_t	*cl;

	if ( clientNum < 0 ) {
		return;
	}

	RS_LoginCancel( clientNum );
	cl = &rs_clients[clientNum];
	memset( cl, 0, sizeof( *cl ) );
	cl->gen = RS_ClientNextGen();
}


void RS_ClientUserinfoChanged( client_t *engineClient ) {
	int			clientNum = RS_ClientNum( engineClient );
	rs_client_t	*cl;

	if ( clientNum < 0 ) {
		return;
	}

	cl = &rs_clients[clientNum];
	RS_ClientRefresh( cl, engineClient );

	// SV_UpdateUserinfo_f() already policed the name before the game saw it,
	// so this only has work left when the game overrode the name itself; a
	// rename then has to tell the game again
	if ( !RS_ClientNamePolicyApply( engineClient, qtrue ) ) {
		SV_DropClient( engineClient, "userinfo string length exceeded" );
		return;
	}
	RS_ClientRefresh( cl, engineClient );
}

#endif // USE_RECORDSYSTEM && DEDICATED
