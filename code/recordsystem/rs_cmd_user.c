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
// rs_cmd_user.c -- ported "!user" and "!my" modules (modules/user/user.c and
// modules/my/my.c)
//
// One action table serves both commands: "!user <name> <action> [options]" and
// "!my [action] [options]", where "!my" is the same question about the asking
// player (modules/my/my.c was a 1210 line copy of modules/user/user.c that only
// differed in the player id it looked up and in the two sentences it used for
// "name" and "stats").
//
// Deviations from the legacy modules:
//  * the legacy ELO actions ("elo", "elopos") are dropped.  The usage text says
//    so; an "elo" word is no action and shows the usage.
//  * the ruleset of the record actions is the shared one of rs_data.h: physic
//    0/1 and mode -1/0 as one "run" ruleset.
//  * "!user" without a name shows the usage.  The legacy answered the "you are
//    NOT logged in" line of "!my" there, because the same check was copied.
//  * one action per call (the first action word wins).  The legacy set one flag
//    per action word and ran every action of the line.
//  * action and option words are compared case insensitively and the map word
//    goes through RS_MapNameClean (lower case, no control characters, no
//    ' " \ %), like the other ported commands.
//  * the data comes from the RS_DataUser*() calls of the data layer; this file
//    formats what they return.
//  * a failed API call answers the shared "can't reach the record service" text.
//  * the record lists ("times", "besttimes", "worsttimes", "bestranks",
//    "worstranks", "mostplayed", "leastplayed", "mostimproved",
//    "leastimproved") show the best time of the player per map, so a run record
//    is one entry and not two.
//  * "timehistory": the first entry of a page is the one with the rank of the
//    time now, every further entry has the rank it had when it was set (the
//    legacy rule).
//  * "recentbeaten"/"tiedranks" compare against the best time of the player on
//    the map.
//  * "alias" lists the nicknames of the player's own records, bounded by the
//    page.  An empty nickname is not an alias.
//  * "stats" keeps the legacy rule of ranking a record inside its stored
//    (map, physic, mode) ruleset, so the "Records: cpm/vq3/ctf" numbers are per
//    stored mode; the record lists use the merged run ruleset.  The name of the
//    block is the player name as returned by the API.
//  * "pos" centres a page of the map ranking on the competition rank of the
//    player's best time.  The distance column is relative to the player's
//    own time, like the legacy module, and a page holds at most the ten
//    entries of the shared rank list.
//  * the page ("startat") is the legacy page of ten entries; a page behind the
//    end shows the header and the rule only, except for "pos", which falls back
//    to the first page like "!top".
//  * every name, map and nickname goes through RS_ChatEscape before it becomes
//    part of a server command, and every number the legacy modules passed as a
//    string is printed with %i.
//

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/user/user.c and modules/my/my.c
#define RS_USER_HR1				"print \"^5-----------------------------------------------------------------^7\n\""
#define RS_USER_HR2				"print \"^5-----------------------------------------------------^7\n\""

#define RS_USER_NOT_LOGGEDIN	"chat \"^7%s^2, you are ^1NOT^2 logged in!^7\""

#define RS_USER_NAME_MY			"chat  \"^7%s^2, you are logged in: \n^2 Name:        ^7%s \n^2 Country:     ^3%s\n^2 Total times: ^3%i^7\""
#define RS_USER_NAME			"print \"^7\n^2 Name:        ^7%s      ^7(^3id %i^7)  \n^2 Country:     ^3%s\n^2 Total times: ^3%i ^7\n\""

#define RS_USER_TIME_MY			"chat \"^7%s^2, you are rank ^3%i ^2of ^3%i ^2with ^3%s ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_USER_TIME_MY_DIF		"chat \"^7%s^2, you are rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0] ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_USER_TIME_MY_NONE	"chat \"^7%s^2, no time found on ^3%s^2 for ^3%s^7\""
#define RS_USER_TIME			"chat \"^7%s^2 is rank ^3%i ^2of ^3%i ^2with ^3%s ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_USER_TIME_DIF		"chat \"^7%s^2 is rank ^3%i ^2of ^3%i ^2with ^3%s ^0[^1%s^0] ^2on map ^3%s ^0[^1%s^0]^7\""
#define RS_USER_TIME_NONE		"chat \"^7%s^2 has no time found on ^3%s^2 for ^3%s^7\""

#define RS_USER_TIMES_LINE1		"print \"\n ^7%s^3's %s Times (^1%s^3)^7\n\""
#define RS_USER_TIMES_PLACE		"print \"^3%3i/%-3i ^7%-12s ^3%9s ^7%-s ^7\n\""

#define RS_USER_TIMEHISTORY_LINE1	"print \"\n ^7%s^3's Time History on %s (^1%s^3)^7\n\""
#define RS_USER_TIMEHISTORY_FIRST	"print \" ^3%3i/%-2i ^7%-s ^3 %9s^7\n\""
#define RS_USER_TIMEHISTORY_PLACE	"print \" ^3%3i/%-2i ^7%-s ^3 %9s ^1%10s^7\n\""

#define RS_USER_STATS_LINE1		"chat \"^7%s^3's stats (^1%s^3)^7\""
#define RS_USER_STATS_LINE3		"chat \"^7 Average Rank [^3%7.2f^7 ]       Efficiency [^3%7.2f^7 ] ^7\""
#define RS_USER_STATS_LINE4		"chat \"^7 Top3 Times   [^3%3d/%3d^7 ]       Top5 Times [^3%3d/%3d^7 ] ^7\""
#define RS_USER_STATS_LINE5		"chat \"^7 Records:  cpm[ ^3%2d^7 ] vq3[ ^3%2d^7 ] ctf[ ^3%2d^7 ]   all[^3%3d^7 ]^7\""

#define RS_USER_STATS_LINE1_OTHER	"print \"^7 %s^3's stats (^1%s^3)^7\n\""
#define RS_USER_STATS_LINE3_OTHER	"print \"^7 Average Rank [^3%7.2f^7 ]       Efficiency [^3%7.2f^7 ] ^7\n\""
#define RS_USER_STATS_LINE4_OTHER	"print \"^7 Top3 Times   [^3%3d/%3d^7 ]       Top5 Times [^3%3d/%3d^7 ] ^7\n\""
#define RS_USER_STATS_LINE5_OTHER	"print \"^7 Records:  cpm[ ^3%2d^7 ] vq3[ ^3%2d^7 ] ctf[ ^3%2d^7 ]   all[^3%3d^7 ]^7\n\""

#define RS_USER_ALIAS_LINE1		"print \"\n ^7%s^3's Used Aliases^7\n\""
#define RS_USER_ALIAS_PLACE		"print \"^3 %3i. ^3(^1%3i^3)  ^7 %s^7\n\""

#define RS_USER_NOENTRY			"chat \"^7%s^2 does ^1NOT^2 have any entry.^7\""
#define RS_USER_NOENTRY_MY		"chat \"^7%s^2, you do ^1NOT^2 have any entry.^7\""

// the "!rankings"/"!top" row formats the two beaten lists reuse
#define RS_USER_RANKINGS_PLACE	"print \"^3%3i/%-3i ^7%-*s ^3%9s ^7%s ^7\n\""
#define RS_USER_TOP_LINE1		"print \"\n^3  Rankings on %s (^1%s^3)^7\n\""
#define RS_USER_TOP_LINE2		"print \"^5-----------------------------------------------------^7\n\""
#define RS_USER_TOP_PLACE		"print \"^3 %3i. ^7%-*s^3 %9s^7  %s%10s^7\n\""

#define RS_USER_USAGE			"print \"^1-> ^2Usage: !user <name> <action> [options..] \n\
    actions: name, stats, time, timehistory, times, besttimes, worsttimes, \n\
            bestranks, worstranks, mostplayed, leastplayed, mostimproved, \n\
            leastimproved, recentbeaten, tiedranks, pos, alias \n\
    the elo/elopos actions are not available \n\
    options: [map] [physic.mode] [startat#] [show] ^7\n\""
#define RS_USER_USAGE_MY		"print \"^1-> ^2Usage: !my <action> [options..] \n\
    actions: name, stats, time, timehistory, times, besttimes, worsttimes, \n\
            bestranks, worstranks, mostplayed, leastplayed, mostimproved, \n\
            leastimproved, recentbeaten, tiedranks, pos, alias \n\
    the elo/elopos actions are not available \n\
    options: [map] [physic.mode] [startat#] [show] ^7\n\""

// legacy MAX_COL_NICK_LENGTH of modules/user/user.c
#define RS_USER_COL_NICK		22
// maximum map name length of the API
#define RS_USER_MAP_LEN			100

typedef struct rs_user_s rs_user_s;

typedef struct rs_useraction_s {
	const char	*word;
	void		( *handler )( rs_user_s *us );
	int			kind;
} rs_useraction_t;

struct rs_user_s {
	char		name[RS_CMDLIB_ARG_LEN];		// the name argument of "!user"
	char		map[RS_CMDLIB_ARG_LEN];
	char		visname[RS_VISNAME_LEN];		// name of the player as returned by the API
	char		clientname[MAX_NAME_LENGTH];	// the name of the asking client
	char		ruleset[RS_CMDLIB_PHYSIC_LEN];
	int			userid;
	int			physic;
	int			mode;
	int			startat;
	const rs_useraction_t *action;
	qboolean	haveName;
	qboolean	byId;							// legacy "id"/"userid" word
	qboolean	own;							// "!my" instead of "!user"
	qboolean	toAll;
	qboolean	failed;
	rs_err_t	err;
	rs_reply_t	reply;
};


// the data layer failed: the reason is in us->err (RS_UserDone logs it)
static void RS_UserFail( rs_user_s *us ) {
	us->failed = qtrue;
}


// the legacy "fix the output from color nicknames": the column is widened by
// the colour codes of the name so "%-*s" lines up
static int RS_UserNickColumn( const char *visname, const char *strip ) {
	int col = RS_USER_COL_NICK;

	if ( (int)strlen( visname ) > (int)strlen( strip ) ) {
		col += (int)( strlen( visname ) - strlen( strip ) );
	}
	return col;
}


static void RS_UserUppercase( const char *in, char *out, int size ) {
	int i;

	for ( i = 0; in != NULL && in[i] != '\0' && i < size - 1; i++ ) {
		char c = in[i];

		out[i] = ( c >= 'a' && c <= 'z' ) ? (char)( c - 'a' + 'A' ) : c;
	}
	out[i] = '\0';
}


static const char *RS_UserListTitle( rs_userlist_t kind ) {
	switch ( kind ) {
		case RS_USER_LIST_BEST:				return "Best";
		case RS_USER_LIST_WORST:			return "Worst";
		case RS_USER_LIST_BESTRANK:			return "Best Ranked";
		case RS_USER_LIST_WORSTRANK:		return "Worst Ranked";
		case RS_USER_LIST_MOSTPLAYED:		return "Most Played";
		case RS_USER_LIST_LEASTPLAYED:		return "Least Played";
		case RS_USER_LIST_MOSTIMPROVED:		return "Most Improved";
		case RS_USER_LIST_LEASTIMPROVED:	return "Least Improved";
		case RS_USER_LIST_RECENTBEATEN:		return "Recently Beaten";
		case RS_USER_LIST_TIEDRANKS:		return "Recently Tied";
		default:							return "Recent";
	}
}


/*
===============
RS_UserListHeader / RS_UserListRow

Header, rule and one row of a record list (the legacy RS_CMD_USER_TIMES_* of
modules/user/user.c, which modules/my/my.c carried verbatim).
===============
*/
static void RS_UserListHeader( rs_user_s *us ) {
	char	name[RS_VISNAME_LEN];

	RS_ChatEscape( us->visname, name, sizeof( name ) );
	RS_ReplyPlayer( &us->reply, RS_USER_TIMES_LINE1, name, RS_UserListTitle( (rs_userlist_t)us->action->kind ), us->ruleset );
	RS_ReplyPlayer( &us->reply, RS_USER_HR1 );
}


static void RS_UserListRow( rs_user_s *us, int dfrank, int dfcnt, const char *third, int mstime, const char *map ) {
	char	escaped[RS_USER_MAP_LEN];
	char	dftime[RS_CMDLIB_DFTIME_LEN];

	RS_ChatEscape( RS_NullStr( map ), escaped, sizeof( escaped ) );
	RS_MStimeToDFTime( mstime, 0, dftime, sizeof( dftime ) );
	RS_ReplyPlayer( &us->reply, RS_USER_TIMES_PLACE, dfrank, dfcnt, third, dftime, escaped );
}


/*
===============
RS_UserActionName

"name" and the legacy alias "country" (modules/user/user.c RS_CMD_USER_NAME,
modules/my/my.c RS_CMD_MY_NAME).  The total is the number of visible records of
the player in every ruleset, the country is upper cased like the legacy
toupper() loop.
===============
*/
static void RS_UserActionName( rs_user_s *us ) {
	rs_userinfo_t	info;
	char			visname[RS_VISNAME_LEN];
	char			typed[RS_CMDLIB_ARG_LEN];
	char			country[16];

	if ( !RS_DataUserInfo( us->userid, &info, &us->err ) ) {
		RS_UserFail( us );
		return;
	}
	if ( !info.found ) {
		RS_ChatEscape( us->own ? us->clientname : us->name, typed, sizeof( typed ) );
		RS_ReplyPlayer( &us->reply, us->own ? RS_USER_NOENTRY_MY : RS_USER_NOENTRY, typed );
		return;
	}

	RS_ChatEscape( info.visname, visname, sizeof( visname ) );
	RS_UserUppercase( info.country, country, sizeof( country ) );

	if ( us->own ) {
		RS_ChatEscape( us->clientname, typed, sizeof( typed ) );
		RS_ReplyPlayer( &us->reply, RS_USER_NAME_MY, typed, visname, country, info.total );
	} else {
		RS_ReplyPlayer( &us->reply, RS_USER_NAME, visname, us->userid, country, info.total );
	}
}


/*
===============
RS_UserActionTime

The rank of the player's best time on the map, modules/user/user.c
RS_CMD_USER_TIME_* and modules/my/my.c RS_CMD_MY_TIME_*.
===============
*/
static void RS_UserActionTime( rs_user_s *us ) {
	rs_rankpos_s	pos;
	char			name[RS_VISNAME_LEN];
	char			escaped[RS_USER_MAP_LEN];
	char			dftime[RS_CMDLIB_DFTIME_LEN];
	char			dif[RS_CMDLIB_DFTIME_LEN];

	// "!my" named the client, "!user" the name returned by the API
	RS_ChatEscape( us->own ? us->clientname : us->visname, name, sizeof( name ) );
	RS_ChatEscape( us->map, escaped, sizeof( escaped ) );

	if ( !RS_DataTimeOf( us->userid, us->map, us->physic, us->mode, &pos, &us->err ) ) {
		RS_UserFail( us );
		return;
	}
	if ( !pos.found ) {
		RS_ReplyPlayer( &us->reply, us->own ? RS_USER_TIME_MY_NONE : RS_USER_TIME_NONE,
			name, escaped, us->ruleset );
		return;
	}

	RS_MStimeToDFTime( pos.mstime, 0, dftime, sizeof( dftime ) );
	RS_DiffString( pos.mstime, pos.record, 2, dif, sizeof( dif ) );

	if ( pos.dfrank == 1 ) {
		RS_ReplyPlayer( &us->reply, us->own ? RS_USER_TIME_MY : RS_USER_TIME,
			name, pos.dfrank, pos.count, dftime, escaped, us->ruleset );
	} else {
		RS_ReplyPlayer( &us->reply, us->own ? RS_USER_TIME_MY_DIF : RS_USER_TIME_DIF,
			name, pos.dfrank, pos.count, dftime, dif, escaped, us->ruleset );
	}
}


/*
===============
RS_UserActionTimeHistory

The history rows of the player on the map, fastest first: the first row of the
page is the row with the rank of the time now (the legacy
RS_CMD_USER_TIMEHISTORY_FIRST_PLACE), every further row has the rank it had when
it was set (the legacy RS_CMD_USER_TIMEHISTORY_PLACE).
===============
*/
static void RS_UserActionTimeHistory( rs_user_s *us ) {
	rs_userhistory_t	history;
	char				escaped[RS_USER_MAP_LEN];
	char				name[RS_VISNAME_LEN];
	char				date[32];
	char				dftime[RS_CMDLIB_DFTIME_LEN];
	char				dif[RS_CMDLIB_DFTIME_LEN];
	int					first = 0;
	int					i;

	if ( !RS_DataUserHistory( us->userid, us->map, us->physic, us->mode, us->startat,
			RS_CMDLIB_PAGE, &history, &us->err ) ) {
		RS_UserFail( us );
		return;
	}

	RS_ChatEscape( us->visname, name, sizeof( name ) );
	RS_ChatEscape( us->map, escaped, sizeof( escaped ) );
	RS_ReplyPlayer( &us->reply, RS_USER_TIMEHISTORY_LINE1, name, escaped, us->ruleset );
	RS_ReplyPlayer( &us->reply, RS_USER_HR2 );

	for ( i = 0; i < history.count; i++ ) {
		const rs_userhistoryrow_t *row = &history.row[i];

		RS_MStimeToDFTime( row->mstime, 0, dftime, sizeof( dftime ) );
		RS_DateStringCet( row->ts, date, sizeof( date ) );

		if ( i == 0 ) {
			first = row->mstime;
			// the rank of the time now, the count of the ruleset now
			RS_ReplyPlayer( &us->reply, RS_USER_TIMEHISTORY_FIRST,
				row->dfranknow, history.countNow, date, dftime );
		} else {
			RS_DiffString( row->mstime, first, 2, dif, sizeof( dif ) );
			RS_ReplyPlayer( &us->reply, RS_USER_TIMEHISTORY_PLACE,
				row->dfrank, row->dfcnt, date, dftime, dif );
		}
	}

	RS_ReplyPlayer( &us->reply, "print \"\n\"" );
}


/*
===============
RS_UserActionTimes / RS_UserActionPlayed / RS_UserActionImproved

The record lists of the player: the newest, the best and the worst of the
ruleset, the best and worst rank, the most and least played maps and the most
and least improved ones.  The list is one entry per map and the data layer
orders it; the third column is the date, the number of history rows or the time
gained.
===============
*/
static void RS_UserActionList( rs_user_s *us ) {
	rs_usermaprow_t	rows[RS_CMDLIB_PAGE];
	int				count = 0;
	int				i;

	if ( !RS_DataUserMapList( us->userid, us->physic, us->mode, (rs_userlist_t)us->action->kind,
			us->startat, rows, &count, RS_CMDLIB_PAGE, &us->err ) ) {
		RS_UserFail( us );
		return;
	}

	RS_UserListHeader( us );
	for ( i = 0; i < count; i++ ) {
		const rs_usermaprow_t	*row = &rows[i];
		char					third[32];

		switch ( (rs_userlist_t)us->action->kind ) {
		case RS_USER_LIST_MOSTPLAYED:
		case RS_USER_LIST_LEASTPLAYED:
			Com_sprintf( third, sizeof( third ), "%i", row->extra );
			break;
		case RS_USER_LIST_MOSTIMPROVED:
		case RS_USER_LIST_LEASTIMPROVED: {
			char dif[RS_CMDLIB_DFTIME_LEN];

			RS_MStimeToDFTime( row->extra, 2, dif, sizeof( dif ) );
			// the legacy RS_CMD_MY_TIMES_PLACE argument "^2 %9s"
			Com_sprintf( third, sizeof( third ), "^2 %9s", dif );
			break;
		}
		default:
			RS_DateStringCet( row->ts, third, sizeof( third ) );
			break;
		}
		RS_UserListRow( us, row->dfrank, row->dfcnt, third, row->mstime, row->map );
	}

	RS_ReplyPlayer( &us->reply, "print \"\n\"" );
}


/*
===============
RS_UserBeaten

"recentbeaten": the records of other players on a map of the player that are
faster than his own best time, newest first.  "tiedranks": the records of other
players with exactly the time of the player's best time on the map.
===============
*/
static void RS_UserBeaten( rs_user_s *us, qboolean tied ) {
	rs_userbeatenrow_t	rows[RS_CMDLIB_PAGE];
	char				dftime[RS_CMDLIB_DFTIME_LEN];
	char				name[RS_VISNAME_LEN];
	char				strip[RS_VISNAME_LEN];
	char				escaped[RS_USER_MAP_LEN];
	int					count = 0;
	int					i;

	if ( !RS_DataUserBeaten( us->userid, us->physic, us->mode, tied, us->startat,
			rows, &count, RS_CMDLIB_PAGE, &us->err ) ) {
		RS_UserFail( us );
		return;
	}

	RS_UserListHeader( us );
	for ( i = 0; i < count; i++ ) {
		RS_ChatEscape( rows[i].visname, name, sizeof( name ) );
		RS_ChatEscape( rows[i].strip_visname, strip, sizeof( strip ) );
		RS_ChatEscape( rows[i].map, escaped, sizeof( escaped ) );
		RS_MStimeToDFTime( rows[i].mstime, 0, dftime, sizeof( dftime ) );

		RS_ReplyPlayer( &us->reply, RS_USER_RANKINGS_PLACE, rows[i].dfrank, rows[i].dfcnt,
			RS_UserNickColumn( name, strip ), name, dftime, escaped );
	}

	RS_ReplyPlayer( &us->reply, "print \"\n\"" );
}


static void RS_UserActionRecentBeaten( rs_user_s *us ) {
	RS_UserBeaten( us, qfalse );
}


static void RS_UserActionTiedRanks( rs_user_s *us ) {
	RS_UserBeaten( us, qtrue );
}


/*
===============
RS_UserActionPos

The page of the map ranking around the player, modules/user/user.c "position"
(the legacy "pos").  The player's own time is the reference of the distance
column: a faster row is green and negative, a slower one red and positive.

The rank of a row is the competition rank of RS_DataTopList() (one COUNT for the
first row of the page, the rest from the order), and the page holds at most
RS_DATA_RANK_ROWS rows, so the legacy "limit + 1" is the size of the shared list.
===============
*/
static void RS_UserActionPos( rs_user_s *us ) {
	rs_rankpos_s	pos;
	rs_ranklist_s	list;
	char			name[RS_VISNAME_LEN];
	char			strip[RS_VISNAME_LEN];
	char			escaped[RS_USER_MAP_LEN];
	char			dftime[RS_CMDLIB_DFTIME_LEN];
	char			dif[RS_CMDLIB_DFTIME_LEN];
	const char		*color;
	int				limit;
	int				beginat;
	int				i;

	if ( !RS_DataTimeOf( us->userid, us->map, us->physic, us->mode, &pos, &us->err ) ) {
		RS_UserFail( us );
		return;
	}
	if ( !pos.found ) {
		RS_ChatEscape( us->own ? us->clientname : us->visname, name, sizeof( name ) );
		RS_ChatEscape( us->map, escaped, sizeof( escaped ) );
		RS_ReplyPlayer( &us->reply, us->own ? RS_USER_TIME_MY_NONE : RS_USER_TIME_NONE,
			name, escaped, us->ruleset );
		return;
	}

	// the legacy window around the position of the player
	limit = RS_CMDLIB_PAGE;
	if ( us->startat > 0 ) {
		limit = us->startat;
	}
	if ( limit > 2 * RS_CMDLIB_PAGE ) {
		limit = 2 * RS_CMDLIB_PAGE;
	}
	beginat = ( pos.dfrank - 1 ) - limit / 2;
	if ( beginat < 0 ) {
		beginat = 0;
	}

	for ( ;; ) {
		if ( !RS_DataTopList( us->map, us->physic, us->mode, 0, beginat, limit, &list, &us->err ) ) {
			RS_UserFail( us );
			return;
		}
		if ( beginat > 0 && list.count == 0 ) {
			// we are overpaged, so show the first page
			beginat = 0;
			continue;
		}
		break;
	}

	RS_ChatEscape( us->map, escaped, sizeof( escaped ) );
	RS_ReplyPlayer( &us->reply, RS_USER_TOP_LINE1, escaped, us->ruleset );
	RS_ReplyPlayer( &us->reply, RS_USER_TOP_LINE2 );

	for ( i = 0; i < list.count; i++ ) {
		const rs_rankrow_t *rankrow = &list.row[i];

		RS_ChatEscape( rankrow->visname, name, sizeof( name ) );
		RS_ChatEscape( rankrow->strip_visname, strip, sizeof( strip ) );
		RS_MStimeToDFTime( rankrow->mstime, 0, dftime, sizeof( dftime ) );

		if ( rankrow->mstime == pos.mstime ) {
			color = "^7";
			RS_MStimeToDFTime( 0, 2, dif, sizeof( dif ) );
		} else if ( rankrow->mstime < pos.mstime ) {
			color = "^2";
			RS_MStimeToDFTime( pos.mstime - rankrow->mstime, 1, dif, sizeof( dif ) );
		} else {
			color = "^1";
			RS_MStimeToDFTime( rankrow->mstime - pos.mstime, 2, dif, sizeof( dif ) );
		}

		RS_ReplyPlayer( &us->reply, RS_USER_TOP_PLACE, rankrow->dfrank,
			RS_UserNickColumn( name, strip ), name, dftime, color, dif );
	}

	RS_ReplyPlayer( &us->reply, "print \"\n\"" );
}


/*
===============
RS_UserActionStats

The stats block of modules/user/user.c and modules/my/my.c.  One API call
gives count, world records, top3, top5 and the average rank per stored
(physic, mode) of the player; the ten legacy lookups each ranked every record
of the player again.

* "records_all" and "records_vq3"/"records_cpm" are the records that are rank 1 of
  their map, the "ctf" number is the rest (legacy: all - vq3 - cpm).  vq3 and
  cpm are the world records of the stored run ruleset (mode -1), so the mode 0
  records of a player are part of the "ctf" rest, exactly like the legacy module
  counted them.
* "efficiency" is the share of those records in the physics of the call (the
  game mode rows when the mode is above 1), as a percentage of the records the
  player has in that ruleset.
===============
*/
static void RS_UserActionStats( rs_user_s *us ) {
	rs_userstat_t	stat[RS_DATA_USER_STATS_MAX];
	int				used = 0;
	int				i;
	char			name[RS_VISNAME_LEN];
	int				recordcount = 0;
	int				recordsAll = 0;
	int				recordsVq3 = 0;
	int				recordsCpm = 0;
	int				recordsMode = 0;
	int				fallback = -1;
	int				top3 = 0;
	int				top5 = 0;
	double			averank = 0;
	double			efficiency = 0;
	const char		*line1;
	const char		*line3;
	const char		*line4;
	const char		*line5;

	if ( !RS_DataUserStats( us->userid, stat, &used, RS_DATA_USER_STATS_MAX, &us->err ) ) {
		RS_UserFail( us );
		return;
	}

	for ( i = 0; i < used; i++ ) {
		recordsAll += stat[i].records;
		if ( stat[i].physic == 0 && stat[i].mode < 0 ) {
			recordsVq3 = stat[i].records;
		} else if ( stat[i].physic == 1 && stat[i].mode < 0 ) {
			recordsCpm = stat[i].records;
		}
		if ( stat[i].physic == us->physic && stat[i].mode == us->mode ) {
			recordcount = stat[i].count;
			top3 = stat[i].top3;
			top5 = stat[i].top5;
			averank = stat[i].averank;
			recordsMode = stat[i].records;
		} else if ( fallback < 0 && stat[i].physic == us->physic && us->mode <= 0 && stat[i].mode <= 0 ) {
			// the answer groups by the stored mode, so a run server that
			// reports 0 finds no mode -1 group (and vice versa); the other run
			// mode of the same physics is the same record set
			fallback = i;
		}
	}
	if ( recordcount == 0 && fallback >= 0 ) {
		recordcount = stat[fallback].count;
		top3 = stat[fallback].top3;
		top5 = stat[fallback].top5;
		averank = stat[fallback].averank;
		recordsMode = stat[fallback].records;
	}
	if ( recordcount > 0 ) {
		int efficiencyRecords = ( us->physic == 0 ) ? recordsVq3 : recordsCpm;

		if ( us->mode > 1 ) {
			efficiencyRecords = recordsMode;
		}
		efficiency = ( (double)efficiencyRecords / (double)recordcount ) * 100.0;
	}

	RS_ChatEscape( us->visname, name, sizeof( name ) );

	if ( us->own ) {
		line1 = RS_USER_STATS_LINE1;
		line3 = RS_USER_STATS_LINE3;
		line4 = RS_USER_STATS_LINE4;
		line5 = RS_USER_STATS_LINE5;
	} else {
		line1 = RS_USER_STATS_LINE1_OTHER;
		line3 = RS_USER_STATS_LINE3_OTHER;
		line4 = RS_USER_STATS_LINE4_OTHER;
		line5 = RS_USER_STATS_LINE5_OTHER;
	}

	RS_ReplyPlayer( &us->reply, line1, name, us->ruleset );
	RS_ReplyPlayer( &us->reply, RS_USER_HR2 );
	RS_ReplyPlayer( &us->reply, line3, averank, efficiency );
	RS_ReplyPlayer( &us->reply, line4, top3, recordcount, top5, recordcount );
	RS_ReplyPlayer( &us->reply, line5, recordsCpm, recordsVq3, recordsAll - ( recordsVq3 + recordsCpm ), recordsAll );
}


/*
===============
RS_UserActionAlias

The nicknames the player used in his own visible records, most used first
(modules/user/user.c "alias").  The nicknames come from one API call for one user.
===============
*/
static void RS_UserActionAlias( rs_user_s *us ) {
	rs_useralias_t	rows[RS_CMDLIB_PAGE];
	char			name[RS_VISNAME_LEN];
	char			alias[RS_VISNAME_LEN];
	int				count = 0;
	int				i;

	if ( !RS_DataUserAliases( us->userid, us->startat, rows, &count, RS_CMDLIB_PAGE, &us->err ) ) {
		RS_UserFail( us );
		return;
	}

	RS_ChatEscape( us->visname, name, sizeof( name ) );

	if ( count == 0 ) {
		RS_ReplyPlayer( &us->reply, us->own ? RS_USER_NOENTRY_MY : RS_USER_NOENTRY, name );
		return;
	}

	RS_ReplyPlayer( &us->reply, RS_USER_ALIAS_LINE1, name );
	RS_ReplyPlayer( &us->reply, RS_USER_HR2 );
	for ( i = 0; i < count; i++ ) {
		RS_ChatEscape( rows[i].nickname, alias, sizeof( alias ) );
		RS_ReplyPlayer( &us->reply, RS_USER_ALIAS_PLACE, us->startat + i + 1, rows[i].count, alias );
	}
	RS_ReplyPlayer( &us->reply, "print \"\n\"" );
}


/*
===============
the action table
===============
*/
static const rs_useraction_t rs_user_actions[] = {
	{ "name",			RS_UserActionName,			0 },
	{ "country",		RS_UserActionName,			0 },
	{ "stats",			RS_UserActionStats,			0 },
	{ "time",			RS_UserActionTime,			0 },
	{ "timehistory",	RS_UserActionTimeHistory,	0 },
	{ "times",			RS_UserActionList,			RS_USER_LIST_RECENT },
	{ "besttimes",		RS_UserActionList,			RS_USER_LIST_BEST },
	{ "worsttimes",		RS_UserActionList,			RS_USER_LIST_WORST },
	{ "bestranks",		RS_UserActionList,			RS_USER_LIST_BESTRANK },
	{ "worstranks",		RS_UserActionList,			RS_USER_LIST_WORSTRANK },
	{ "mostplayed",		RS_UserActionList,		RS_USER_LIST_MOSTPLAYED },
	{ "leastplayed",	RS_UserActionList,		RS_USER_LIST_LEASTPLAYED },
	{ "mostimproved",	RS_UserActionList,		RS_USER_LIST_MOSTIMPROVED },
	{ "leastimproved",	RS_UserActionList,		RS_USER_LIST_LEASTIMPROVED },
	{ "recentbeaten",	RS_UserActionRecentBeaten,	RS_USER_LIST_RECENTBEATEN },
	{ "tiedranks",		RS_UserActionTiedRanks,		RS_USER_LIST_TIEDRANKS },
	{ "pos",			RS_UserActionPos,			0 },
	{ "position",		RS_UserActionPos,			0 },
	{ "alias",			RS_UserActionAlias,			0 },
};

#define RS_USER_ACTIONS	( (int)( sizeof( rs_user_actions ) / sizeof( rs_user_actions[0] ) ) )


static const rs_useraction_t *RS_UserActionFind( const char *word ) {
	int i;

	for ( i = 0; i < RS_USER_ACTIONS; i++ ) {
		if ( !Q_stricmp( rs_user_actions[i].word, word ) ) {
			return &rs_user_actions[i];
		}
	}
	return NULL;
}


// The actions behind the shared cooldown (rs_cmdlib.h): the stats block counts
// the rank of every record of the player, the four lists below are expensive
// for the API.  The other lists are one call over the player's own
// records and need no throttle.
static rs_heavycmd_t RS_UserHeavyClass( const rs_useraction_t *action ) {
	if ( action->handler == RS_UserActionStats ) {
		return RS_HEAVY_USER_STATS;
	}

	switch ( (rs_userlist_t)action->kind ) {
		case RS_USER_LIST_RECENTBEATEN:
		case RS_USER_LIST_TIEDRANKS:
			return RS_HEAVY_USER_BEATEN;
		case RS_USER_LIST_MOSTPLAYED:
		case RS_USER_LIST_LEASTPLAYED:
			return RS_HEAVY_USER_PLAYED;
		case RS_USER_LIST_MOSTIMPROVED:
		case RS_USER_LIST_LEASTIMPROVED:
			return RS_HEAVY_USER_IMPROVED;
		default:
			return RS_HEAVY_NONE;
	}
}


/*
===============
RS_UserWork

Worker thread: resolve the player of "!user" (the shared fuzzy lookup with its
"Matched Users" list) and run the action.
===============
*/
static void RS_UserWork( rs_job_t *job ) {
	rs_user_s		*us = (rs_user_s *)RS_JobData( job );
	rs_userlookup_s	lookup;
	char			typed[RS_CMDLIB_ARG_LEN];

	RS_ReplyInit( &us->reply, us->toAll );

	if ( us->haveName ) {
		if ( !RS_DataUserFind( us->name, us->byId, &lookup, &us->err ) ) {
			RS_UserFail( us );
			return;
		}
		if ( lookup.count == 0 ) {
			RS_ChatEscape( us->name, typed, sizeof( typed ) );
			RS_ReplyPlayer( &us->reply, RS_USER_NOENTRY, typed );
			return;
		}
		if ( lookup.count > 1 ) {
			// ambiguous, the legacy "Matched Users" list and no action
			RS_ReplyUserMatches( &us->reply, us->name, &lookup );
			return;
		}
		us->userid = lookup.match[0].id;
		Q_strncpyz( us->visname, lookup.match[0].visname, sizeof( us->visname ) );
	}

	us->action->handler( us );
}


static void RS_UserDone( rs_job_t *job ) {
	rs_user_s	*us = (rs_user_s *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );
	RS_HeavyCommandFinished( RS_UserHeavyClass( us->action ) );

	if ( us->failed ) {
		Com_Printf( "^1RecordSystem: %s query failed: %s^7\n", us->own ? "!my" : "!user", us->err.text );
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
		return;
	}

	RS_ReplySend( &us->reply, clientNum );
}


static void RS_UserUsage( client_t *cl, qboolean own, qboolean toAll ) {
	SV_SendServerCommand( toAll ? NULL : cl, "%s", own ? RS_USER_USAGE_MY : RS_USER_USAGE );
}


/*
===============
RS_UserCommand

Main thread.  The legacy "!user <name> <action> [options]" and
"!my <action> [options]" argument loop: the first free word of "!user" is the
player, every word that is not an action is the map (the legacy loop kept the
last one).
===============
*/
static void RS_UserCommand( client_t *cl, int firstArg, qboolean own ) {
	const char		*argv[RS_CMDLIB_ARGS];
	const char		*plain[RS_CMDLIB_ARGS];
	rs_cmdargs_t	args;
	rs_client_t		*rscl;
	rs_user_s		*us;
	rs_job_t		*job;
	int				clientNum = RS_ClientNum( cl );
	int				argc;
	int				count = 0;
	int				first;
	int				i;
	rs_heavycmd_t	heavy;
	qboolean		byId = qfalse;

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );

	rscl = RS_Client( clientNum );
	if ( own && ( rscl == NULL || rscl->userid == 0 ) ) {
		char name[MAX_NAME_LENGTH];

		RS_ChatEscape( cl->name, name, sizeof( name ) );
		SV_SendServerCommand( cl, RS_USER_NOT_LOGGEDIN, name );
		RS_CommandFinished( clientNum );
		return;
	}

	us = (rs_user_s *)calloc( 1, sizeof( *us ) );
	if ( us == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	// the legacy modules read "id"/"userid" anywhere in the argument list
	for ( i = 0; i < argc; i++ ) {
		if ( !Q_stricmp( argv[i], "id" ) || !Q_stricmp( argv[i], "userid" ) ) {
			byId = qtrue;
			continue;
		}
		plain[count++] = argv[i];
	}

	RS_InitCommonArgs( &args, RS_CurrentPhysic(), RS_CurrentMode(), RS_CMDLIB_PAGE );
	RS_ParseCommonArgs( plain, count, &args );

	first = 0;
	if ( !own ) {
		if ( args.count < 1 ) {
			// the legacy printed the "not logged in" line of "!my" here
			RS_UserUsage( cl, own, args.show );
			RS_CommandFinished( clientNum );
			free( us );
			return;
		}
		Q_strncpyz( us->name, args.arg[0], sizeof( us->name ) );
		us->haveName = qtrue;
		first = 1;
	}

	for ( i = first; i < args.count; i++ ) {
		const rs_useraction_t *action = RS_UserActionFind( args.arg[i] );

		if ( action != NULL ) {
			// one action per call, the first action word wins
			if ( us->action == NULL ) {
				us->action = action;
			}
		} else {
			RS_MapNameClean( args.arg[i], us->map, sizeof( us->map ) );
		}
	}

	us->physic = args.physic;
	us->mode = args.mode;
	us->startat = args.startat;
	heavy = ( us->action != NULL ) ? RS_UserHeavyClass( us->action ) : RS_HEAVY_NONE;
	if ( us->startat > RS_CMDLIB_MAX_PAGE ) {
		us->startat = RS_CMDLIB_MAX_PAGE;
	}
	us->own = own;
	us->byId = byId;
	us->toAll = args.show;
	Q_strncpyz( us->clientname, cl->name, sizeof( us->clientname ) );
	RS_PhysicModeString( us->physic, us->mode, us->ruleset, sizeof( us->ruleset ) );

	if ( us->map[0] == '\0' ) {
		RS_CurrentMapName( us->map, sizeof( us->map ) );
	}

	if ( own ) {
		us->userid = rscl->userid;
		Q_strncpyz( us->visname, rscl->visname, sizeof( us->visname ) );
	}

	if ( args.show ) {
		RS_ChatEchoCommand( cl, firstArg );
	}

	if ( us->action == NULL ) {
		// no action word, or only "show": the legacy usage reply
		RS_UserUsage( cl, own, us->toAll );
		RS_CommandFinished( clientNum );
		free( us );
		return;
	}

	if ( !RS_HeavyCommandAllow( heavy ) ) {
		free( us );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_UserWork, RS_UserDone );
	if ( job == NULL ) {
		free( us );
		RS_HeavyCommandFinished( heavy );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	RS_JobSetData( job, us, NULL );

	if ( !RS_JobSubmit( job ) ) {
		RS_HeavyCommandFinished( heavy );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}


/*
===============
RS_CmdUser / RS_CmdMy

!user <name> <action> [map] [physic.mode] [startat##] [show] [id]
!my <action> [map] [physic.mode] [startat##] [show]
===============
*/
void RS_CmdUser( client_t *cl, int firstArg ) {
	RS_UserCommand( cl, firstArg, qfalse );
}


void RS_CmdMy( client_t *cl, int firstArg ) {
	RS_UserCommand( cl, firstArg, qtrue );
}

#endif // USE_RECORDSYSTEM && DEDICATED
