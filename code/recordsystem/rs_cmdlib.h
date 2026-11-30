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
// rs_cmdlib.h -- helpers shared by the ported "!cmd" modules
//
// The time string, the argument parser, the user lookup, the "can't reach"
// text and the chat echo are shared by every command.  They live here once.

#ifndef RS_CMDLIB_H
#define RS_CMDLIB_H

#include "../qcommon/q_shared.h"

#include "rs_data.h"
#include "rs_client.h"

#define RS_CMDLIB_ARG_LEN		80		// legacy MAX_MAP_LENGTH for a map or nick
#define RS_CMDLIB_ARGS			8		// positional arguments a command reads
#define RS_CMDLIB_PAGE			10		// legacy MAX_LIMIT_LENGTH
#define RS_CMDLIB_MATCHES		10		// legacy user lookup "LIMIT 10"
#define RS_CMDLIB_PHYSIC_LEN	24		// legacy RS_PHYSIC_STR_SIZE
#define RS_CMDLIB_DFTIME_LEN	16
#define RS_CMDLIB_MAX_PAGE		3000	// legacy "startat" and "page#" bound
#define RS_CMDLIB_MAPNAME		64		// legacy forbiddenMap_t.mapname[64]

// A command reply is collected in the job data and sent from its completion, so
// the size is bounded here.  The legacy modules appended to 1024 byte chat
// buffers without a limit (random.c even overflowed a malloc'd 600 byte string).
#define RS_CMDLIB_REPLY			16384


/* ---- time strings, legacy sdk/modules.c:48-150 ---- */

// opt: 0 = "m:ss.mmm", 1 = "-m:ss.mmm", 2 = "+m:ss.mmm" (caller's buffer)
void RS_MStimeToDFTime( int mstime, int opt, char *buf, int size );
// "m:ss.mmm", "s.mmm", "m:s" and the other legacy forms; 0 when it cannot be
// read as a time (legacy atoi_dftime accepted every character as a digit)
int RS_DFTimeToMStime( const char *dftime );
// reads digits up to the next ':', '.' or the end, index is advanced
int RS_AtoiDFTime( const char *dftime, int *index );


/* ---- ruleset name and the shared argument parser ---- */

// "vq3", "cpm", "vq3.<1-7>", "cpm.<1-7>" (legacy physic_string)
void RS_PhysicModeString( int physic, int mode, char *buf, int size );

typedef struct rs_cmdargs_s {
	// defaults of the current game, overwritten by the arguments
	int			physic;
	int			mode;
	// rows per page, used by "more"
	int			page;
	// first row to show
	int			startat;
	int			more;		// number of "more" words
	qboolean	show;		// legacy "show": the reply goes to every player
	qboolean	ruleset;		// a vq3/cpm/mode word selected the ruleset ("!rankings" and
							// "!popular" only filter when one was typed)
	// arguments that are not a keyword, in the order they were typed
	int			count;
	char		arg[RS_CMDLIB_ARGS][RS_CMDLIB_ARG_LEN];
} rs_cmdargs_t;

// memset and set physic/mode/page
void RS_InitCommonArgs( rs_cmdargs_t *args, int physic, int mode, int page );
// vq3|cpm|vq3.N|cpm.N, mode.N, show, more, startatNN, everything else is a
// positional argument.  argv is the token list after the command name.
void RS_ParseCommonArgs( const char *const *argv, int argvCount, rs_cmdargs_t *args );
// main thread: copy Cmd_Argv(firstArg..) into a plain array for the parser
int RS_CmdArgv( int firstArg, const char **argv, int maxArgs );
// legacy "we are overpaged, so show first page": returns 0 when startat > 0 and
// the page came back empty, startat otherwise
int RS_PagingClamp( int startat, int rows );
// A plain decimal number and nothing else, range checked: the first character
// is a digit, so "3abc" is no number.  The legacy modules read every argument
// with atoi(), so "clientkick 3abc" was client 3 and a map called "17abyss" was
// the number 17.  One copy replaces RS_AdminNumber, RS_NumberArg,
// RS_ChallengeNumber and RS_RankCmdNumber.
qboolean RS_ParseInt( const char *text, int min, int max, int *value );

// legacy !find "page##": the row offset pageSize * (page - 1) of a page number
// in 2..RS_CMDLIB_MAX_PAGE, startat for everything else.  The legacy copy of
// this parse was strncpy() into a char[5] and overflowed the stack for
// "page12345".
int RS_PageStartat( const char *word, int pageSize, int startat );


/* ---- !ratemap ---- */

#define RS_CMDLIB_RATE_MIN	1		// 0 maps would build "rate0=rate0+1"
#define RS_CMDLIB_RATE_MAX	5
// qtrue for the rating word of a vote; the legacy module skipped this range
// check when "show" was typed
qboolean RS_RateValueValid( int value );


/* ---- text of user origin ---- */

// "" for a NULL string, the legacy modules printed "(null)" or crashed
const char *RS_NullStr( const char *text );
// escape %, _ and ! of a search pattern with '!' as the escape character;
// returns the length or -1 when the buffer is too small.
int RS_LikeEscape( const char *in, char *out, int size );
// rewrite user text for a chat "..." server command: '"' becomes '\'' like the
// legacy modules did by hand, control characters (newlines included) are
// dropped and the result is cut to size - 1 bytes
void RS_ChatEscape( const char *in, char *out, int size );


/* ---- map name and the current game (main thread) ---- */

// Lower case and validate a map name from a command: control characters and
// the four characters that can break a request value or a printf even when
// escaped (' " \ %) are dropped, the rest is kept (_, -, ., +, # and [] are
// part of real map names).  Returns the length, 0 when nothing is left.
int RS_MapNameClean( const char *in, char *out, int size );

// main thread: the map the server runs, cleaned by RS_MapNameClean
// (the legacy GetCurrentMap() read the "mapname" serverinfo key)
void RS_CurrentMapName( char *buf, int size );
// main thread: legacy GetCurrentPhysic(), the df_promode cvar, 0 = vq3
int RS_CurrentPhysic( void );
// main thread: legacy GetCurrentMode(), the defrag_mode cvar, -1 = run
int RS_CurrentMode( void );

// the "[±diff]" of the one line record replies ("!time", "!rank", ...): the
// distance between a time and the record of the ruleset, formatted as a df time
// with opt 1 ("-m:ss.mmm") or opt 2 ("+m:ss.mmm")
void RS_DiffString( int mstime, int record, int opt, char *buf, int size );

// "YYYY-MM-DD HH:MM" in UTC of a record timestamp.  The legacy
// modules called gmtime() on a pointer to an int (undefined behaviour on a
// 64 bit time_t) and gmtime() returns one shared buffer, which two worker
// threads must not share; this uses the reentrant form.
void RS_DateString( int timestamp, char *buf, int size );
// "YYYY-MM-DD HH:MM cet" of a record timestamp, the record lists of
// the legacy user/my modules (the UTC time two hours ahead, literal zone name)
void RS_DateStringCet( int timestamp, char *buf, int size );


/* ---- !top row, !popular bar and time range ---- */

// one row of "!top" (the player list and the vq3+cpm list) as the legacy
// RS_CMD_TOP_FIRST_PLACE / RS_CMD_TOP_PLACE server command.  country and date
// are empty outside the detail mode, recordColor is "^7" for a record below
// defrag_version 19112 and "^3" for a newer one.  Returns the length or -1 when
// the buffer is too small.
int RS_TopRowText( char *buf, int size, int position, const char *country,
	int colNick, const char *visname, const char *recordColor,
	const char *dftime, const char *diff, const char *date, qboolean firstPlace );

// legacy "!popular" bar: the count relative to the highest count in ten steps.
// The legacy code divided by maxCount before it looked at zero.
int RS_PopularBarLen( int count, int maxCount );

// a time range word of "!popular": lastday/lastweek/lastmonth/lastyear,
// "last" (a week) and "last<digits>" (days), "alltime"/"all" (0).  A day count
// is capped at RS_CMDLIB_MAX_DAYS; qfalse when the word is no time range.
#define RS_CMDLIB_MAX_DAYS	3650
qboolean RS_PopularDays( const char *word, int *days );


/* ---- map features (!mapinfo names, !find words) ---- */
//
// The legacy modules decoded the weapons/items/funcs bitmask of a map
// with three blocks of "if (x & 0x..) strcat(...)" (~150 lines, copied into
// mapinfo and automapinfo) and searched the same names again in !find.

typedef struct rs_feature_s {
	int			bit;
	const char	*name;		// the "!find +feature" word
	const char	*label;		// the "!mapinfo" name, NULL = name
} rs_feature_t;

// rs_feature_kind_t is declared in rs_data.h (the data layer filters on it)

// the table of one kind, terminated by bit 0
const rs_feature_t *RS_FeatureTable( rs_feature_kind_t kind, int *count );
// the name of the feature field the bits belong to: "weapons", "items", "funcs"
const char *RS_FeatureColumn( rs_feature_kind_t kind );
// "gaunt mg TA:chain " of the set bits in table order, one space after every
// name like the legacy strcat(); -1 when the buffer is too small.  The label of
// the table is what "!mapinfo" prints.
int RS_FeatureNames( rs_feature_kind_t kind, int bits, char *buf, int size );
// every word of a kind as "!find" knows it ("gaunt mg chain ... "), the
// feature legend of "!find help"; -1 when the buffer is too small
int RS_FeatureWords( rs_feature_kind_t kind, char *buf, int size );
// qfalse when the word is no feature of that kind, the bit otherwise
qboolean RS_FeatureBit( rs_feature_kind_t kind, const char *name, int *bit );
// the kind a "!find +<feature>" word selects; qfalse when there is none
qboolean RS_FeatureLookup( const char *name, rs_feature_kind_t *kind, int *bit );


/* ---- guard of the heavy commands ---- */
//
// The API calls of !popular, !find, !random, the country and the combined list
// of !top, !rankings and the record lists of !user are expensive for the API.  The chat dispatcher only throttles one client, so
// a few players on different IPs could run them back to back and hold every
// worker (and then trip the request timeouts).
//
// One guard per command class, main thread only: a second command of a class
// answers the busy text while a job of that class is in flight, and a run that
// itself took RS_CMDLIB_HEAVY_SLOW ms keeps the class closed for
// RS_CMDLIB_HEAVY_COOLDOWN ms.  A cheap call is not
// throttled, an expensive one cannot be started again in a loop.

typedef enum {
	RS_HEAVY_NONE = -1,
	RS_HEAVY_POPULAR = 0,
	RS_HEAVY_FIND,
	RS_HEAVY_RANDOM,
	RS_HEAVY_TOP_COUNTRIES,
	RS_HEAVY_TOP_COMBINED,
	RS_HEAVY_RANKINGS,
	RS_HEAVY_USER_STATS,
	RS_HEAVY_USER_BEATEN,	// recentbeaten and tiedranks
	RS_HEAVY_USER_PLAYED,	// mostplayed and leastplayed
	RS_HEAVY_USER_IMPROVED,	// mostimproved and leastimproved
	RS_HEAVY_COUNT
} rs_heavycmd_t;

#define RS_CMDLIB_HEAVY_COOLDOWN	5000	// pause after a slow run
#define RS_CMDLIB_HEAVY_SLOW		1000	// a run this long blocks its class afterwards
#define RS_CMDLIB_HEAVY_STALE		120000	// completion that never came (session reset)

// main thread: qfalse when the class is busy or cooling down, qtrue marks it
// as running
qboolean RS_HeavyCommandAllow( rs_heavycmd_t cmd );
// main thread: the job of the class is gone (completion or a failed queue)
void RS_HeavyCommandFinished( rs_heavycmd_t cmd );


/* ---- "can't reach the record service" ---- */

// The message 25 legacy modules declared for themselves, one place now: the
// player gets the legacy text when a command cannot reach the API.
void RS_CommandDBErrorReply( client_t *cl );


/* ---- reply of a command job ---- */
//
// A handler appends one complete server command per line on the worker thread
// ("print \"...\"" or "chat \"...\""), the completion sends them on the main
// thread.  RS_ReplyPlayer is the legacy "(arg_show ? NULL : cl)" recipient: the
// client, or everybody when RS_ReplyInit() got show.  RS_ReplyClient always
// answers the asking client (the legacy ratemap sent its chat lines to the
// client inside a reply that is broadcast) and RS_ReplyAll always broadcasts
// (the legacy me/version banners).

typedef struct rs_reply_s {
	char		line[RS_CMDLIB_REPLY];
	int			len;
	qboolean	toAll;
	qboolean	overflow;
} rs_reply_t;

void RS_ReplyInit( rs_reply_t *reply, qboolean toAll );
void RS_ReplyPlayer( rs_reply_t *reply, const char *fmt, ... ) FORMAT_PRINTF( 2, 3 );
void RS_ReplyClient( rs_reply_t *reply, const char *fmt, ... ) FORMAT_PRINTF( 2, 3 );
void RS_ReplyAll( rs_reply_t *reply, const char *fmt, ... ) FORMAT_PRINTF( 2, 3 );
// main thread: send the collected lines, clientNum < 0 or an invalid slot goes
// to the server console
void RS_ReplySend( const rs_reply_t *reply, int clientNum );


/* ---- packed broadcast lines (main thread) ---- */
//
// SV_SendServerCommand() silently drops a command above 1022 characters and
// SV_AddServerCommand() drops a client with "Server command overflow" when 65
// commands are pending (MAX_RELIABLE_COMMANDS).  A board of 40 players sent as
// one command per player is therefore a disconnect risk.  The packer collects
// the text of several "print" lines and sends it as one command of at most
// RS_LINEPACK_MAX characters of text.

#define RS_LINEPACK_MAX		900		// bytes of text of one print command

typedef struct rs_linepack_s {
	client_t	*to;			// recipient of the pending text, NULL = all
	char		text[RS_LINEPACK_MAX + 1];
	int			len;
} rs_linepack_t;

void RS_LinePackInit( rs_linepack_t *pack );
// appends the text of one printed line (no surrounding quote).  A different
// recipient or a full buffer flushes the pending text first.  As with the format
// of SV_SendServerCommand, the text must not contain a double quote
void RS_LinePackAdd( rs_linepack_t *pack, client_t *to, const char *fmt, ... ) FORMAT_PRINTF( 3, 4 );
void RS_LinePackAddV( rs_linepack_t *pack, client_t *to, const char *fmt, va_list argptr );
// sends the pending text to its recipient and clears the packer
void RS_LinePackFlush( rs_linepack_t *pack );


/* ---- user lookup by name or by id: RS_DataUserFind() of rs_data.h ---- */

// worker thread: the legacy "Matched Users (name)" list, one entry per line
void RS_ReplyUserMatches( rs_reply_t *reply, const char *name, const rs_userlookup_s *lookup );


/* ---- tie name list of "!rank" ---- */

// names per line, the legacy "if ((i % 8) == 0)" flush of rank.c
#define RS_CMDLIB_TIE_NAMES 8

// worker thread: one line of the name list that precedes the "are tied at rank"
// chat line of "!rank".  index is the position of names[0] inside the tie
// group (the first two names are joined differently) and last says that this
// chunk ends the group, so the last name drops its separator.
void RS_ReplyRankTieNames( rs_reply_t *reply, const char *const *names, int count, int index, qboolean last );

#endif // RS_CMDLIB_H
