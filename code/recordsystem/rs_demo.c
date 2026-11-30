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
// rs_demo.c -- per client server demo recorder

/*
The legacy proxy built its server demos from scratch on the game VM side: a
fake gamestate without baselines and without a checksum feed, and one snapshot
per frame written as a full playerstate against a zeroed entity baseline, with
no PVS and no area bits (scouts.task-1.md §5).  This module records what the
client would actually have received instead:

  - the gamestate as SV_SendClientGameState builds it: every configstring, the
    baselines and the real checksum feed,
  - one snapshot per server frame at sv_fps for the recording client,
    independent of its rate and snaps settings,
  - deltas against the previously recorded frame, with a full frame (lastframe
    0) every second so a damaged or dropped frame cannot break the file, and
  - the reliable server commands the client was sent, so configstring updates
    (chat, scores, cp, cs ...) replay correctly.

Snapshots come from the engine's own builder (SV_BuildClientSnapshotInto), so
PVS, portal areas and the areabits are the ones the client got.  Its ent[]
array points into the shared snapshot entity ring, so every frame is deep
copied; only the copied frames are kept, in two heap slots per recording
client.

Everything runs on the main thread: RS_DemoFrame() is called from RS_Frame()
right after SV_IssueNewSnapshot() released the snapshot ring, so building a
recording snapshot allocates exactly the common snapshot the connected clients
of this frame share.
*/

#include "rs_local.h"
#include "rs_timer.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// the demo file contract of the legacy proxy and of defrag.racing
// (ServerDemoPath.php accepts ".dm_<digits>")
#define RS_DEMO_EXT				".dm_68"
// legacy DEMO_RECORDOVERTIME: how much of the run after the finish is kept
#define RS_DEMO_OVERTIME		( 2 * ( 8 * 60 ) )
// the playerHistory index keeps the new demo plus the one old entry with the
// highest mstime, whose files are the ones that are deleted; only the first
// entries of the file are read back
#define RS_DEMO_HISTORY_MAX		4
#define RS_DEMO_HISTORY_KEEP	2
// legacy rs_serverdemo.c truncates the sanitised map name to 39 characters
#define RS_DEMO_MAP_LEN			39
// a start that failed (no memory, no handle, gamestate overflow) is retried
// after this long instead of on every server frame
#define RS_DEMO_RETRY_MS		5000
// MAX_FILE_HANDLES is 64 for the whole engine: one open demo per player, plus
// the transient reads of the record system and of the game VM
#define RS_DEMO_MAX_RECORDERS	40
// SV_SendServerCommand() only sends longer commands to longstr clients,
// because older clients overflow on them (the q3msgboom advisory)
#define RS_DEMO_MAX_COMMAND		1022

/*
A recorded frame: the clientSnapshot_t the engine would have written plus the
entityState_t values its ent[] pointers refer to.  The pointers are repointed
at the copies so SV_EmitPacketEntities() can delta encode the two frames the
same way SV_WriteSnapshotToClient() does.
*/
typedef struct rs_demo_frame_s {
	clientSnapshot_t	frame;
	entityState_t		ents[MAX_SNAPSHOT_ENTITIES];
} rs_demo_frame_t;

typedef struct rs_demo_s {
	qboolean		recording;
	fileHandle_t	file;
	char			tmp[MAX_OSPATH];	// qpath of the in progress file
	int				gen;				// rs_client generation of the recording client
	int				sequence;			// demo message number of the next record
	int				prev_sequence;		// message number of the last written snapshot, 0 = none
	int				frames_since_key;	// snapshots since the last full frame
	int				cmd_seq;			// last server command sequence in the demo
	int				start_time;			// sv.time when recording started
	int				prev_pm_type;		// ps->pm_type of the previous frame
	int				prev_timerflags;	// ps->stats[TIMER_FLAGS] of the previous frame
	int				finish_time;		// sv.time when the overtime window ends, 0 = no finish
	int				finish_mstime;		// defrag time of the finished run
	int				finish_userid;		// login user id at the moment of the finish
	int				finish_promode;		// df_promode at the moment of the finish
	int				finish_mode;			// defrag_mode at the moment of the finish
	int				retry_time;			// sv.time before which a failed start is not retried
	qboolean		save;				// the finished run belongs to a logged in player
	qboolean		truncated;			// the file starts in the middle of a run, see rs_demo_maxminutes
	rs_demo_frame_t	*prev;
	rs_demo_frame_t	*cur;
} rs_demo_t;

static rs_demo_t	rs_demos[MAX_CLIENTS];
// open demo files, one file handle each, see RS_DEMO_MAX_RECORDERS
static int			rs_demo_recorders;
// sv.time of the last demo frame; RS_Frame runs more often than the server
// ticks, and a demo must not carry two snapshots with the same serverTime
static int			rs_demo_frame_time;
// sv.time the recorder cap was last reported at, so a full server does not
// print the same line per client and retry
static int			rs_demo_cap_print_time;


/* naming and paths, legacy rs_serverdemo.c */

/*
===============
RS_DemoMapName

legacy: lower cased, the forbidden characters replaced by '_', at most 39
characters.  The consumer parses the map back out of the file name, so this
must not change.
===============
*/
static void RS_DemoMapName( char *buf, int size ) {
	const char	*map = ( sv_mapname != NULL ) ? sv_mapname->string : "";
	int			len, i;

	len = (int)strlen( map );
	if ( len > RS_DEMO_MAP_LEN ) {
		len = RS_DEMO_MAP_LEN;
	}
	if ( len > size - 1 ) {
		len = size - 1;
	}

	for ( i = 0; i < len; i++ ) {
		char c = map[i];
		if ( c >= 'A' && c <= 'Z' ) {
			c = (char)( c - 'A' + 'a' );
		}
		switch ( c ) {
			case ' ': case '/': case '*': case '?': case ':':
			case '\\': case '<': case '>': case '|':
				c = '_';
				break;
			default:
				break;
		}
		buf[i] = c;
	}
	buf[len] = '\0';
}


/*
===============
RS_DemoPhysicDir

legacy: "cpm"/"vq3" on a run server, "ctf_cpm_<mode>"/"ctf_vq3_<mode>" when
defrag_mode is a CTF mode.  The physics and the mode are the ones captured at
the finish, because "cpm <map>" and "vq3 <map>" change df_promode before the
map they spawn ends the recording.
===============
*/
static void RS_DemoPhysicDir( char *buf, int size, int promode, int mode ) {
	if ( mode > 0 ) {
		Com_sprintf( buf, size, "ctf_%s_%i", promode ? "cpm" : "vq3", mode );
	} else {
		Q_strncpyz( buf, promode ? "cpm" : "vq3", size );
	}
}


static void RS_DemoTmpPath( char *buf, int size, int clientNum ) {
	Com_sprintf( buf, size, "serverdemos/server_%i/tmp/%i%s",
		RS_ServerId(), clientNum, RS_DEMO_EXT );
}


/* playerHistory index, legacy refreshPlayerDemoHistory without libxml2 */

typedef struct rs_demo_history_item_s {
	char	filename[MAX_OSPATH];
	int		mstime;
} rs_demo_history_item_t;

typedef struct rs_demo_history_s {
	int						count;
	int						num_items;
	rs_demo_history_item_t	items[RS_DEMO_HISTORY_MAX];
} rs_demo_history_t;


static void RS_DemoXmlUnescape( char *text ) {
	char	*src = text;
	char	*dst = text;

	while ( *src != '\0' ) {
		if ( *src == '&' ) {
			if ( !strncmp( src, "&amp;", 5 ) ) { *dst++ = '&'; src += 5; continue; }
			if ( !strncmp( src, "&lt;", 4 ) ) { *dst++ = '<'; src += 4; continue; }
			if ( !strncmp( src, "&gt;", 4 ) ) { *dst++ = '>'; src += 4; continue; }
			if ( !strncmp( src, "&quot;", 6 ) ) { *dst++ = '"'; src += 6; continue; }
		}
		*dst++ = *src++;
	}
	*dst = '\0';
}


static void RS_DemoXmlEscape( const char *text, char *buf, int size ) {
	int len = 0;

	while ( *text != '\0' ) {
		const char *rep = NULL;
		switch ( *text ) {
			case '&': rep = "&amp;"; break;
			case '<': rep = "&lt;"; break;
			case '>': rep = "&gt;"; break;
			case '"': rep = "&quot;"; break;
			default: break;
		}
		if ( rep != NULL ) {
			int rep_len = (int)strlen( rep );
			if ( len + rep_len >= size ) {
				break;
			}
			memcpy( buf + len, rep, rep_len );
			len += rep_len;
			text++;
		} else {
			if ( len + 1 >= size ) {
				break;
			}
			buf[len++] = *text++;
		}
	}
	buf[len] = '\0';
}


/*
===============
RS_DemoXmlAttribute

Reads the value of the attribute name in one element, up to the closing quote.
===============
*/
static qboolean RS_DemoXmlAttribute( const char *elem, const char *name, char *buf, int size ) {
	char	pattern[64];
	const char *found;
	int		len;

	Com_sprintf( pattern, sizeof( pattern ), " %s=\"", name );
	found = strstr( elem, pattern );
	if ( found == NULL ) {
		return qfalse;
	}
	found += strlen( pattern );
	len = (int)strcspn( found, "\"" );
	if ( len > size - 1 ) {
		len = size - 1;
	}
	memcpy( buf, found, len );
	buf[len] = '\0';
	RS_DemoXmlUnescape( buf );

	return qtrue;
}


static void RS_DemoHistoryParse( const char *text, rs_demo_history_t *history ) {
	const char	*item;
	char		value[64];

	memset( history, 0, sizeof( *history ) );

	item = strstr( text, "<History" );
	if ( item != NULL && RS_DemoXmlAttribute( item, "count", value, sizeof( value ) ) ) {
		history->count = atoi( value );
	}

	item = text;
	while ( ( item = strstr( item, "<Item" ) ) != NULL && history->num_items < RS_DEMO_HISTORY_MAX ) {
		rs_demo_history_item_t *slot = &history->items[history->num_items];

		if ( !RS_DemoXmlAttribute( item, "filename", slot->filename, sizeof( slot->filename ) ) ) {
			break;
		}
		if ( RS_DemoXmlAttribute( item, "mstime", value, sizeof( value ) ) ) {
			slot->mstime = atoi( value );
		}
		history->num_items++;
		item += 5;
	}
}


/*
===============
RS_DemoHistoryDrop

Deletes the demo file an index entry points at, and the packed copy next to
it.  The file is located by the "serverdemos/" segment of the entry: the
record system writes "<fs_game>/<qpath>" and the legacy proxy wrote an
absolute OS path, so the prefix cannot be required.  keep is the qpath of the
demo that was just saved, which is never deleted: the same map, user id and
run time twice produce the same file name.
===============
*/
static void RS_DemoHistoryDrop( const char *filename, const char *keep ) {
	char			qpath[MAX_OSPATH];
	char			ospath[MAX_OSPATH];
	const char		*src;

	src = strstr( filename, "serverdemos/" );
	if ( src == NULL ) {
		return;
	}
	// FS_Remove() has no traversal check and the index is written by the
	// legacy proxy too
	if ( strstr( src, ".." ) != NULL ) {
		return;
	}
	if ( !Q_stricmp( src, keep ) ) {
		return;
	}
	Q_strncpyz( qpath, src, sizeof( qpath ) );

	Q_strncpyz( ospath, FS_BuildOSPath( Cvar_VariableString( "fs_homepath" ), NULL, qpath ), sizeof( ospath ) );
	FS_Remove( ospath );

	Com_sprintf( qpath, sizeof( qpath ), "%s.gz", src );
	Q_strncpyz( ospath, FS_BuildOSPath( Cvar_VariableString( "fs_homepath" ), NULL, qpath ), sizeof( ospath ) );
	FS_Remove( ospath );
}


/*
===============
RS_DemoHistoryUpdate

Rewrites serverdemos/server_<id>/playerHistory/[<promode>][<mode>][<userid>]_<map>.xml
with the new demo first and at most two entries, exactly like the legacy
refreshPlayerDemoHistory().  The demo that drops out is deleted.  The promode,
the mode and the user id are the ones captured at the finish, so a "cpm" or
"vq3" map change inside the overtime window cannot move the entry.
===============
*/
static void RS_DemoHistoryUpdate( const rs_demo_t *d, const char *demoQpath, const char *map ) {
	char				qpath[MAX_OSPATH];
	char				entry[MAX_OSPATH + 64];
	char				escaped[MAX_OSPATH * 2];
	char				text[8192];
	char				out[8192];
	int					len, count, dropped, i;
	fileHandle_t		file;
	rs_demo_history_t	history;

	Com_sprintf( qpath, sizeof( qpath ), "serverdemos/server_%i/playerHistory/[%i][%i][%i]_%s.xml",
		RS_ServerId(), d->finish_promode, d->finish_mode, d->finish_userid, map );

	memset( &history, 0, sizeof( history ) );

	len = FS_FOpenFileRead( qpath, &file, qtrue );
	if ( file != FS_INVALID_HANDLE ) {
		if ( len > 0 ) {
			// the index never holds more than a handful of entries; a file
			// that somehow grew past the buffer is read as far as it fits
			int read = ( len < (int)sizeof( text ) - 1 ) ? len : (int)sizeof( text ) - 1;
			FS_Read( text, read, file );
			text[read] = '\0';
			RS_DemoHistoryParse( text, &history );
		}
		FS_FCloseFile( file );
	}

	// the attribute carries "<fs_game>/<qpath>"; the legacy proxy wrote the
	// absolute OS path here, RS_DemoHistoryDrop() accepts both
	Com_sprintf( entry, sizeof( entry ), "%s/%s", Cvar_VariableString( "fs_game" ), demoQpath );
	RS_DemoXmlEscape( entry, escaped, sizeof( escaped ) );

	count = ( history.count < RS_DEMO_HISTORY_KEEP ) ? history.count + 1 : history.count;

	Com_sprintf( out, sizeof( out ),
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?><History count=\"%i\">"
		"<Item filename=\"%s\" mstime=\"%i\"/>",
		count, escaped, d->finish_mstime );

	// the entry with the highest mstime of the old file is the one that drops
	// out, legacy compared the same way
	dropped = -1;
	for ( i = 0; i < history.num_items; i++ ) {
		if ( dropped < 0 || history.items[i].mstime > history.items[dropped].mstime ) {
			dropped = i;
		}
	}

	for ( i = 0; i < history.num_items; i++ ) {
		if ( history.count >= RS_DEMO_HISTORY_KEEP && i == dropped ) {
			continue;
		}
		len = (int)strlen( out );
		RS_DemoXmlEscape( history.items[i].filename, escaped, sizeof( escaped ) );
		Com_sprintf( out + len, sizeof( out ) - len, "<Item filename=\"%s\" mstime=\"%i\"/>",
			escaped, history.items[i].mstime );
	}

	len = (int)strlen( out );
	Com_sprintf( out + len, sizeof( out ) - len, "</History>" );

	file = FS_FOpenFileWrite( qpath );
	if ( file == FS_INVALID_HANDLE ) {
		RS_Printf( "serverdemo: cannot write %s\n", qpath );
		return;
	}
	FS_Write( out, (int)strlen( out ), file );
	FS_FCloseFile( file );

	if ( history.count >= RS_DEMO_HISTORY_KEEP && dropped >= 0 ) {
		RS_DemoHistoryDrop( history.items[dropped].filename, demoQpath );
	}
}


/* recording */

static void RS_DemoFreeFrames( rs_demo_t *d ) {
	free( d->prev );
	free( d->cur );
	d->prev = NULL;
	d->cur = NULL;
}


/*
===============
RS_DemoWriteMessage

Writes one demo record: [int32 sequence][int32 length][payload].  The payload
is what the client got from the netchan, so it ends with the svc_EOF that
SV_Netchan_Transmit() appends to every server message.
===============
*/
static void RS_DemoWriteMessage( rs_demo_t *d, msg_t *msg ) {
	int len;

	MSG_WriteByte( msg, svc_EOF );

	len = LittleLong( d->sequence );
	FS_Write( &len, 4, d->file );
	len = LittleLong( msg->cursize );
	FS_Write( &len, 4, d->file );
	FS_Write( msg->data, msg->cursize, d->file );

	d->sequence++;
}


/*
===============
RS_DemoWriteServerCommands

Writes the reliable server commands the client was sent since the last
record, the same set SV_UpdateServerCommandsToClient() would send it.  This
is where configstring updates ("cs <i> <value>") reach the demo.
===============
*/
static void RS_DemoWriteServerCommands( client_t *cl, rs_demo_t *d, msg_t *msg ) {
	int seq;

	if ( cl->reliableSequence - d->cmd_seq <= 0 ) {
		return;
	}

	// the client cannot hold more than MAX_RELIABLE_COMMANDS unacknowledged
	// commands either, so a stalled client must not append older ones
	if ( cl->reliableSequence - d->cmd_seq > MAX_RELIABLE_COMMANDS ) {
		d->cmd_seq = cl->reliableSequence - MAX_RELIABLE_COMMANDS;
	}

	for ( seq = d->cmd_seq + 1; seq <= cl->reliableSequence; seq++ ) {
		const char *command = cl->reliableCommands[ seq & ( MAX_RELIABLE_COMMANDS - 1 ) ];

		// only longstr clients are sent these, a playback client keeps the
		// sequence number but must not receive the overflow of q3msgboom
		if ( strlen( command ) > RS_DEMO_MAX_COMMAND ) {
			continue;
		}
		// a published demo must not contain a device login code: exactly the
		// code print line is dropped, and its sequence number advances on like
		// the sequence number of the overflow above
		if ( strncmp( command, RS_LOGIN_DEMO_CODE_PREFIX,
				sizeof( RS_LOGIN_DEMO_CODE_PREFIX ) - 1 ) == 0 ) {
			continue;
		}
		MSG_WriteByte( msg, svc_serverCommand );
		MSG_WriteLong( msg, seq );
		MSG_WriteString( msg, command );
	}

	d->cmd_seq = cl->reliableSequence;
}


static void RS_DemoDrop( rs_demo_t *d ) {
	char qpath[MAX_OSPATH];
	char ospath[MAX_OSPATH];

	Q_strncpyz( qpath, d->tmp, sizeof( qpath ) );
	Q_strncpyz( ospath, FS_BuildOSPath( Cvar_VariableString( "fs_homepath" ), NULL, qpath ), sizeof( ospath ) );
	FS_Remove( ospath );
}


static void RS_DemoSave( rs_demo_t *d ) {
	char	map[RS_DEMO_MAP_LEN + 1];
	char	physic[32];
	char	demo[MAX_OSPATH];
	char	ospath[MAX_OSPATH];

	RS_DemoMapName( map, sizeof( map ) );
	RS_DemoPhysicDir( physic, sizeof( physic ), d->finish_promode, d->finish_mode );

	Com_sprintf( demo, sizeof( demo ), "serverdemos/server_%i/%s/%s[%i][%i]%s",
		RS_ServerId(), physic, map, d->finish_mstime, d->finish_userid, RS_DEMO_EXT );

	// FS_Rename does not create the target directory
	Q_strncpyz( ospath, FS_BuildOSPath( Cvar_VariableString( "fs_homepath" ), NULL, demo ), sizeof( ospath ) );
	FS_CreatePath( ospath );

	FS_Rename( d->tmp, demo );
	if ( !FS_FileExists( demo ) ) {
		RS_Printf( "serverdemo: cannot save '%s'\n", demo );
		return;
	}

	RS_Printf( "serverdemo: saved '%s' (map '%s', mstime %i, userid %i)\n",
		demo, map, d->finish_mstime, d->finish_userid );

	RS_DemoHistoryUpdate( d, demo, map );
}


/*
===============
RS_DemoStop

Closes the file and either keeps the demo (the run finished and the player
was logged in when the timer stopped) or throws the temporary file away.  A
truncated file started in the middle of the run and is never kept: it would
be filed under the run time of a finish it does not show.
===============
*/
static void RS_DemoStop( int clientNum ) {
	rs_demo_t *d = &rs_demos[clientNum];
	int len = -1;

	if ( !d->recording ) {
		return;
	}

	if ( d->file != FS_INVALID_HANDLE ) {
		// the terminator a demo file needs to be recognized as complete
		FS_Write( &len, 4, d->file );
		FS_Write( &len, 4, d->file );
		FS_FCloseFile( d->file );
		d->file = FS_INVALID_HANDLE;
	}
	rs_demo_recorders--;

	if ( d->save && !d->truncated && d->finish_userid > 0 ) {
		RS_DemoSave( d );
	} else {
		// the login state at this moment, not the user id a finish captured:
		// a player that went spectator is still logged in here, one that
		// disconnected has already been cleared
		RS_Printf( "serverdemo: dropped '%s' (client %i, userid %i)\n",
			d->tmp, clientNum, RS_Client( clientNum )->userid );
		RS_DemoDrop( d );
	}

	RS_DemoFreeFrames( d );

	d->recording = qfalse;
	d->save = qfalse;
	d->truncated = qfalse;
	d->finish_time = 0;
	d->finish_mstime = 0;
	d->finish_userid = 0;
	d->finish_promode = 0;
	d->finish_mode = 0;
	d->prev_sequence = 0;
	d->frames_since_key = 0;
	d->gen = 0;
}


/*
===============
RS_DemoStart

Opens tmp/<clientNum>.dm_68 and writes the gamestate the client would have
received: configstrings, baselines, client number and the real checksum feed.
A failed start is not retried on every server frame: no memory, no free file
handle or an overflowing gamestate would be rebuilt 125 times per second.
===============
*/
static void RS_DemoStart( int clientNum, qboolean truncated ) {
	client_t		*cl = &svs.clients[clientNum];
	rs_demo_t		*d = &rs_demos[clientNum];
	entityState_t	nullstate;
	msg_t			msg;
	byte			buf[MAX_MSGLEN_BUF];
	int				i;
	int				maxrecorders = ( rs_cvars.demo_maxrecorders != NULL ) ? rs_cvars.demo_maxrecorders->integer : RS_DEMO_MAX_RECORDERS;

	d->retry_time = 0;

	if ( rs_demo_recorders >= maxrecorders ) {
		// one open file handle per player must stay well below MAX_FILE_HANDLES
		if ( rs_demo_cap_print_time == 0 || sv.time - rs_demo_cap_print_time >= 0 ) {
			RS_Printf( "serverdemo: %i of %i recorders in use, not recording client %i\n",
				rs_demo_recorders, maxrecorders, clientNum );
			rs_demo_cap_print_time = sv.time + RS_DEMO_RETRY_MS * 2;
		}
		d->retry_time = sv.time + RS_DEMO_RETRY_MS;
		return;
	}

	d->prev = (rs_demo_frame_t *)calloc( 1, sizeof( *d->prev ) );
	d->cur = (rs_demo_frame_t *)calloc( 1, sizeof( *d->cur ) );
	if ( d->prev == NULL || d->cur == NULL ) {
		RS_DemoFreeFrames( d );
		RS_Printf( "serverdemo: out of memory, not recording client %i\n", clientNum );
		d->retry_time = sv.time + RS_DEMO_RETRY_MS;
		return;
	}

	RS_DemoTmpPath( d->tmp, sizeof( d->tmp ), clientNum );
	d->file = FS_FOpenFileWrite( d->tmp );
	if ( d->file == FS_INVALID_HANDLE ) {
		RS_Printf( "serverdemo: cannot open '%s'\n", d->tmp );
		RS_DemoFreeFrames( d );
		d->retry_time = sv.time + RS_DEMO_RETRY_MS;
		return;
	}

	d->recording = qtrue;
	rs_demo_recorders++;
	d->sequence = 1;			// the gamestate is demo message number 1
	d->prev_sequence = 0;
	d->frames_since_key = 0;
	// the gamestate marks the server command sequence, so the commands the
	// client already holds must not be written a second time
	d->cmd_seq = cl->reliableSequence;
	d->start_time = sv.time;
	// prev_timerflags deliberately survives: it belongs to the player, so a
	// demo that is restarted after a saved run does not see the stop bit of
	// that run as a new edge
	d->finish_time = 0;
	d->finish_mstime = 0;
	d->finish_userid = 0;
	d->finish_promode = 0;
	d->finish_mode = 0;
	d->save = qfalse;
	d->truncated = truncated;
	d->gen = RS_ClientGen( clientNum );

	MSG_Init( &msg, buf, MAX_MSGLEN );
	msg.allowoverflow = qtrue;
	MSG_Bitstream( &msg );

	// every server to client message acknowledges the last client command
	MSG_WriteLong( &msg, cl->lastClientCommand );

	MSG_WriteByte( &msg, svc_gamestate );
	MSG_WriteLong( &msg, cl->reliableSequence );

	for ( i = 0; i < MAX_CONFIGSTRINGS; i++ ) {
		if ( sv.configstrings[i] == NULL || sv.configstrings[i][0] == '\0' ) {
			continue;
		}
		MSG_WriteByte( &msg, svc_configstring );
		MSG_WriteShort( &msg, i );
		MSG_WriteBigString( &msg, sv.configstrings[i] );
	}

	Com_Memset( &nullstate, 0, sizeof( nullstate ) );
	for ( i = 0; i < MAX_GENTITIES; i++ ) {
		if ( !sv.baselineUsed[i] ) {
			continue;
		}
		MSG_WriteByte( &msg, svc_baseline );
		MSG_WriteDeltaEntity( &msg, &nullstate, &sv.svEntities[i].baseline, qtrue );
	}

	MSG_WriteByte( &msg, svc_EOF );
	MSG_WriteLong( &msg, clientNum );
	MSG_WriteLong( &msg, sv.checksumFeed );

	if ( msg.overflowed ) {
		// the client would have been dropped with the same overflow
		RS_Printf( "serverdemo: gamestate overflow for client %i, not recording\n", clientNum );
		FS_FCloseFile( d->file );
		d->file = FS_INVALID_HANDLE;
		RS_DemoDrop( d );
		RS_DemoFreeFrames( d );
		rs_demo_recorders--;
		d->recording = qfalse;
		d->truncated = qfalse;
		d->retry_time = sv.time + RS_DEMO_RETRY_MS;
		d->gen = 0;
		return;
	}

	RS_DemoWriteMessage( d, &msg );
}


/*
===============
RS_DemoWriteSnapshot

Builds the snapshot of this server frame for the recording client and appends
it as a delta against the previously recorded one.
===============
*/
static void RS_DemoWriteSnapshot( int clientNum ) {
	client_t			*cl = &svs.clients[clientNum];
	rs_demo_t			*d = &rs_demos[clientNum];
	const clientSnapshot_t	*from;
	clientSnapshot_t	built;
	msg_t				msg;
	byte				buf[MAX_MSGLEN_BUF];
	int					lastframe;
	int					keyframes;
	int					cmd_seq;
	int					i;
	qboolean			keyframe;

	// a full frame once per second: reading the file stays robust even if a
	// record was lost, and a player can seek back a second at a time
	keyframes = sv_fps->integer > 0 ? sv_fps->integer : 20;
	keyframe = ( d->prev_sequence == 0 || d->frames_since_key >= keyframes ) ? qtrue : qfalse;
	if ( !keyframe ) {
		lastframe = d->sequence - d->prev_sequence;
		// a gap (an overflowed frame) must not reach the single delta byte
		if ( lastframe <= 0 || lastframe > 255 ) {
			keyframe = qtrue;
			lastframe = 0;
		}
	} else {
		lastframe = 0;
	}

	// the engine's own builder: PVS, portal areas and the areabits the client
	// of this frame gets; ent[] points into the shared snapshot entity ring
	SV_BuildClientSnapshotInto( cl, &built );

	d->cur->frame = built;
	for ( i = 0; i < built.num_entities && i < MAX_SNAPSHOT_ENTITIES; i++ ) {
		d->cur->ents[i] = *built.ents[i];
		d->cur->frame.ents[i] = &d->cur->ents[i];
	}
	d->cur->frame.num_entities = i;

	from = keyframe ? NULL : &d->prev->frame;

	MSG_Init( &msg, buf, MAX_MSGLEN );
	msg.allowoverflow = qtrue;
	MSG_Bitstream( &msg );

	MSG_WriteLong( &msg, cl->lastClientCommand );
	cmd_seq = d->cmd_seq;
	RS_DemoWriteServerCommands( cl, d, &msg );

	MSG_WriteByte( &msg, svc_snapshot );
	MSG_WriteLong( &msg, sv.time );
	MSG_WriteByte( &msg, lastframe );
	MSG_WriteByte( &msg, svs.snapFlagServerBit );
	MSG_WriteByte( &msg, d->cur->frame.areabytes );
	MSG_WriteData( &msg, d->cur->frame.areabits, d->cur->frame.areabytes );

	if ( from != NULL ) {
		MSG_WriteDeltaPlayerstate( &msg, &from->ps, &d->cur->frame.ps );
	} else {
		MSG_WriteDeltaPlayerstate( &msg, NULL, &d->cur->frame.ps );
	}

	SV_EmitPacketEntities( from, &d->cur->frame, &msg );

	if ( msg.overflowed ) {
		// skip this frame: the next one deltas from the last written frame
		// again, and missing one snapshot does not break the chain.  The
		// commands were not written, so the next record has to carry them.
		d->cmd_seq = cmd_seq;
		Com_DPrintf( "serverdemo: snapshot overflow for client %i\n", clientNum );
		return;
	}

	d->prev_sequence = d->sequence;
	RS_DemoWriteMessage( d, &msg );
	d->frames_since_key = keyframe ? 0 : d->frames_since_key + 1;

	// the frame just written is the delta base of the next one
	{
		rs_demo_frame_t *swap = d->prev;
		d->prev = d->cur;
		d->cur = swap;
	}
}


void RS_DemoFrame( void ) {
	int				i;
	client_t		*cl;
	rs_demo_t		*d;
	playerState_t	*ps;
	int				timerflags;
	int				maxminutes;
	qboolean		restart;

	if ( rs_cvars.noserverdemos == NULL ) {
		return;
	}

	if ( rs_cvars.noserverdemos->integer ) {
		for ( i = 0; i < MAX_CLIENTS; i++ ) {
			rs_demos[i].save = qfalse;
			RS_DemoStop( i );
		}
		return;
	}

	if ( !RS_Enabled() || sv.state != SS_GAME || sv.gameClients == NULL || svs.clients == NULL ) {
		return;
	}

	// RS_Frame runs on every engine frame, the server only ticks at sv_fps
	if ( sv.time == rs_demo_frame_time ) {
		return;
	}
	rs_demo_frame_time = sv.time;

	maxminutes = ( rs_cvars.demo_maxminutes != NULL ) ? rs_cvars.demo_maxminutes->integer : 30;

	for ( i = 0; i < sv.maxclients && i < MAX_CLIENTS; i++ ) {
		cl = &svs.clients[i];
		d = &rs_demos[i];

		// a dropped client keeps the slot as a zombie for a while, which is
		// where a demo of a finished run is saved with its recorded user id
		if ( d->recording && ( cl->state < CS_ACTIVE || d->gen != RS_ClientGen( i ) ) ) {
			RS_DemoStop( i );
		}

		if ( cl->state < CS_ACTIVE || cl->netchan.remoteAddress.type == NA_BOT ) {
			continue;
		}

		ps = SV_GameClientNum( i );

		// legacy IsSpectator(): a spectator observes another player or is in
		// freelook, and never has a demo of its own
		// legacy stopClientDemoRecording() kept saveDemo here: a run that
		// finished inside the overtime window is still saved
		if ( ps->clientNum != i || ps->pm_type == PM_SPECTATOR ) {
			RS_DemoStop( i );
			d->prev_timerflags = 0;
			d->prev_pm_type = ps->pm_type;
			continue;
		}

		// legacy IsRespawned(): a new life starts a new demo, and keeps the
		// demo of a run that finished just before the respawn
		if ( d->prev_pm_type != PM_NORMAL && ps->pm_type == PM_NORMAL ) {
			RS_DemoStop( i );
			d->prev_timerflags = 0;
		}
		d->prev_pm_type = ps->pm_type;

		// the run demo must not grow without a bound; the restarted file
		// starts in the middle of the run, so it is never saved
		restart = qfalse;
		if ( d->recording && maxminutes > 0 && sv.time - d->start_time > maxminutes * 60000 ) {
			RS_Printf( "serverdemo: client %i exceeded rs_demo_maxminutes, restarting\n", i );
			RS_DemoStop( i );
			restart = qtrue;
		}

		if ( !d->recording ) {
			if ( sv.time - d->retry_time < 0 ) {
				continue;
			}
			RS_DemoStart( i, restart );
		}
		if ( !d->recording ) {
			continue;
		}

		RS_DemoWriteSnapshot( i );

		// legacy timer edge detection on ps->stats[TIMER_FLAGS]
		timerflags = ps->stats[RS_TIMER_FLAGS];

		if ( ( timerflags & RS_TIMER_FLAG_START ) != ( d->prev_timerflags & RS_TIMER_FLAG_START )
			&& ( timerflags & RS_TIMER_FLAG_ON ) ) {
			d->prev_timerflags = timerflags;
		}

		if ( ( timerflags & RS_TIMER_FLAG_STOP ) != ( d->prev_timerflags & RS_TIMER_FLAG_STOP )
			&& !( timerflags & RS_TIMER_FLAG_ON ) ) {
			// the run is over: keep recording for the overtime, then save
			d->prev_timerflags = timerflags;
			d->finish_time = sv.time + RS_DEMO_OVERTIME;
			d->finish_mstime = RS_TimerValue( ps );
			// the user id and the physics are taken now, so a logout or a
			// "cpm <map>" during the overtime window cannot lose the demo or
			// file it under the wrong physics (legacy read both at save time)
			d->finish_userid = RS_Client( i )->userid;
			d->finish_promode = Cvar_VariableIntegerValue( "df_promode" );
			d->finish_mode = Cvar_VariableIntegerValue( "defrag_mode" );
			d->save = ( d->finish_userid > 0 ) ? qtrue : qfalse;
		}

		if ( d->finish_time > 0 && d->finish_time < sv.time ) {
			RS_DemoStop( i );
		}
	}
}


/*
===============
RS_DemoMapEnd

No demo may stay open across a map or a match change: the gamestate and the
baselines of the recorded file would no longer match what follows.
===============
*/
void RS_DemoMapEnd( void ) {
	int i;

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		RS_DemoStop( i );
		// the timer of the new map starts from scratch
		rs_demos[i].prev_timerflags = 0;
		rs_demos[i].prev_pm_type = 0;
	}
	rs_demo_frame_time = 0;
}


/*
===============
RS_DemoMapStart

Removes the temporary files a crash or a kill left behind.  Runs after
RS_DemoMapEnd(), so no recording client owns one of them any more.
===============
*/
void RS_DemoMapStart( void ) {
	char	qpath[MAX_OSPATH];
	char	ospath[MAX_OSPATH];
	int		i;

	if ( rs_cvars.noserverdemos != NULL && rs_cvars.noserverdemos->integer ) {
		return;
	}
	if ( !RS_Enabled() ) {
		return;
	}

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		RS_DemoTmpPath( qpath, sizeof( qpath ), i );
		Q_strncpyz( ospath, FS_BuildOSPath( Cvar_VariableString( "fs_homepath" ), NULL, qpath ), sizeof( ospath ) );
		FS_Remove( ospath );
	}
	rs_demo_frame_time = 0;
}


#endif // USE_RECORDSYSTEM && DEDICATED
