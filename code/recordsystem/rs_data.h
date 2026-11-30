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
// rs_data.h -- the data layer of the record system
//
// The commands never see a query language, JSON or a connection.  They fill a
// small request, call one of the functions below and format the plain result
// structs.  The functions are blocking and are only called from a worker thread
// (the work() of a job); they never call an engine function.  What answers the
// calls is a pluggable backend, chosen by name at start (rs_data_backend.h): the
// HTTP backend (rs_data_http.c) or the null backend (rs_data_null.c).
//
// Conventions:
//  * every function returns qtrue on success; on failure *err says why
//  * text in the structs is the Latin1/ASCII of the game, the backend converts
//  * results are bounded: arrays have a fixed size and the caller passes the
//    limit it wants

#ifndef RS_DATA_H
#define RS_DATA_H

#include "../qcommon/q_shared.h"

#include "rs_client.h"
#include "rs_login.h"

// ---- errors ---------------------------------------------------------------

typedef enum {
	RS_ERR_NONE = 0,
	RS_ERR_NOT_FOUND,		// the thing asked for does not exist
	RS_ERR_DENIED,			// refused: wrong credentials, no right
	RS_ERR_RATE_LIMITED,
	RS_ERR_UNAVAILABLE,		// transient: no connection, timeout, outage
	RS_ERR_UNCONFIGURED,	// the data side lacks the feature (missing table or grant, login disabled)
	RS_ERR_BAD_REQUEST,
	RS_ERR_INTERNAL			// anything else, e.g. an unexpected API answer
} rs_errcode_t;

typedef struct rs_err_s {
	rs_errcode_t	code;
	char			text[256];	// for the server log, never for the player
	// RS_ERR_UNAVAILABLE only: the failure was an answer of the data side (HTTP
	// 429 or 5xx) and not a connection error or timeout.  The record queue gives
	// those up after RS_RECORD_RETRY_LIMIT attempts, a connection error is retried
	// without a limit.  RS_ErrSet clears it, the HTTP backend sets it.
	qboolean		limited;
} rs_err_t;


// ---- sizes ----------------------------------------------------------------

// maximum map name length of the API plus room
#define RS_DATA_MAP_LEN			128
// the biggest page any list returns
#define RS_DATA_PAGE_MAX		16
// the fuzzy user lookup returns at most this many matches
#define RS_DATA_USER_MATCHES	10
// (physic, mode) classes a player can have records in: 2 physics x 8 modes
#define RS_DATA_USER_STATS_MAX	24


// ---- device login (worker thread) -----------------------------------------

typedef struct rs_login_start_req_s {
	char		name[RS_LOGIN_PLAYER_NAME_LEN + 1];	// colour codes stripped
	char		ip[64];								// bare host of the player
	int			server_id;
	int			client_num;
	qboolean	cleanup;		// the day-old rows may be dropped in this call
} rs_login_start_req_t;

typedef struct rs_login_start_res_s {
	int			id;
	char		code[RS_LOGIN_CODE_LEN + 1];
} rs_login_start_res_t;

// A new code for the slot; the previous pending code of the slot is invalidated.
// The code is built from the OS CSPRNG.
qboolean RS_DataLoginStart( const rs_login_start_req_t *req, rs_login_start_res_t *res, rs_err_t *err );
// best effort: the pending code is cancelled
qboolean RS_DataLoginCancel( int serverId, int id, rs_err_t *err );

typedef enum {
	RS_LOGIN_POLL_PENDING = 0,	// not confirmed yet, keep the code (never returned in a row)
	RS_LOGIN_POLL_APPLIED,
	RS_LOGIN_POLL_DENIED,
	RS_LOGIN_POLL_EXPIRED,		// expired, used by somebody else or gone
	RS_LOGIN_POLL_FAILED		// consume worked but the login could not be built
} rs_login_poll_kind_t;

typedef struct rs_login_poll_row_s {
	int						id;
	rs_login_poll_kind_t	kind;
	int						userid;						// APPLIED only
	char					visname[RS_VISNAME_LEN];	// APPLIED only
} rs_login_poll_row_t;

// One call for all pending codes of the server.  Only codes that are decided
// get a row, a code that is still pending (or whose consume failed for now)
// has none.  A code that is applied is consumed atomically: one caller wins.
qboolean RS_DataLoginPoll( int serverId, const int *ids, int count,
	rs_login_poll_row_t *rows, int *rowCount, int rowsMax, rs_err_t *err );

typedef struct rs_login_password_res_s {
	int			userid;
	char		visname[RS_VISNAME_LEN];
} rs_login_password_res_t;

// Legacy name + password login, only behind rs_login_password 1.  RS_ERR_DENIED
// for wrong credentials, RS_ERR_UNAVAILABLE when there is no connection.  The
// login bookkeeping (RS_DataUserTouchLogin) is part of it.  A backend without
// passwords answers RS_ERR_UNCONFIGURED.
qboolean RS_DataLoginPassword( const char *username, const char *password, int serverId,
	rs_login_password_res_t *res, rs_err_t *err );

// the account is filed under this server (last_active, last_login)
qboolean RS_DataUserTouchLogin( int serverId, int userid, rs_err_t *err );
// the account is no longer on a server
qboolean RS_DataUserLogout( int userid, rs_err_t *err );


// ---- users ----------------------------------------------------------------

typedef struct rs_usermatch_s {
	int		id;
	char	visname[RS_VISNAME_LEN];
	char	strip_visname[RS_VISNAME_LEN];
} rs_usermatch_t;

typedef struct rs_userlookup_s {
	int				count;		// 0 = no match, 1 = unambiguous, > 1 = list
	rs_usermatch_t	match[RS_DATA_USER_MATCHES];
} rs_userlookup_s;

// The fuzzy lookup of a player: an exact strip_visname match when it is unique,
// then a unique prefix, then a substring, ordered by id.  Wildcards in the text
// are literal.  byId compares the user id.
qboolean RS_DataUserFind( const char *nameOrId, qboolean byId, rs_userlookup_s *out, rs_err_t *err );

typedef struct rs_userinfo_s {
	qboolean	found;
	char		visname[RS_VISNAME_LEN];
	char		country[16];
	int			total;		// visible records of the player in every ruleset
} rs_userinfo_t;

qboolean RS_DataUserInfo( int userid, rs_userinfo_t *out, rs_err_t *err );

// one (physic, mode) class of the stats block, ranked inside its stored ruleset
typedef struct rs_userstat_s {
	int		physic;
	int		mode;
	int		count;
	int		records;	// rank 1 rows of the class
	int		top3;
	int		top5;
	double	averank;
} rs_userstat_t;

qboolean RS_DataUserStats( int userid, rs_userstat_t *stats, int *count, int statsMax, rs_err_t *err );

// the record lists of a player, one entry per map (the best visible row)
typedef enum {
	RS_USER_LIST_RECENT = 0,
	RS_USER_LIST_RECENTBEATEN,
	RS_USER_LIST_TIEDRANKS,
	RS_USER_LIST_BEST,
	RS_USER_LIST_WORST,
	RS_USER_LIST_BESTRANK,
	RS_USER_LIST_WORSTRANK,
	RS_USER_LIST_MOSTPLAYED,
	RS_USER_LIST_LEASTPLAYED,
	RS_USER_LIST_MOSTIMPROVED,
	RS_USER_LIST_LEASTIMPROVED
} rs_userlist_t;

typedef struct rs_usermaprow_s {
	char	map[RS_DATA_MAP_LEN];
	int		mstime;
	int		ts;			// unix time of the record
	int		dfrank;
	int		dfcnt;
	int		extra;		// MOSTPLAYED/LEASTPLAYED: history rows; MOSTIMPROVED/LEASTIMPROVED: ms gained
} rs_usermaprow_t;

// RECENT, BEST, WORST, BESTRANK, WORSTRANK, MOSTPLAYED, LEASTPLAYED, MOSTIMPROVED, LEASTIMPROVED
qboolean RS_DataUserMapList( int userid, int physic, int mode, rs_userlist_t kind, int startat,
	rs_usermaprow_t *rows, int *count, int limit, rs_err_t *err );

typedef struct rs_userbeatenrow_s {
	char	map[RS_DATA_MAP_LEN];
	int		mstime;
	int		ts;
	char	visname[RS_VISNAME_LEN];		// the other player
	char	strip_visname[RS_VISNAME_LEN];
	int		dfrank;
	int		dfcnt;
} rs_userbeatenrow_t;

// RECENTBEATEN (tied false): faster records of other players on the maps of the
// player.  TIEDRANKS (tied true): records with exactly his time.
qboolean RS_DataUserBeaten( int userid, int physic, int mode, qboolean tied, int startat,
	rs_userbeatenrow_t *rows, int *count, int limit, rs_err_t *err );

typedef struct rs_userhistoryrow_s {
	int		mstime;
	int		ts;
	int		dfrank;		// rank when the time was set
	int		dfcnt;		// records of the ruleset when it was set
	int		dfranknow;	// rank of the time now
} rs_userhistoryrow_t;

typedef struct rs_userhistory_s {
	int					count;
	int					countNow;		// records of the ruleset on the map now
	rs_userhistoryrow_t	row[RS_DATA_PAGE_MAX];
} rs_userhistory_t;

qboolean RS_DataUserHistory( int userid, const char *map, int physic, int mode, int startat,
	int limit, rs_userhistory_t *out, rs_err_t *err );

typedef struct rs_useralias_s {
	char	nickname[RS_VISNAME_LEN];
	int		count;
} rs_useralias_t;

qboolean RS_DataUserAliases( int userid, int startat, rs_useralias_t *rows, int *count, int limit, rs_err_t *err );


// ---- admin ----------------------------------------------------------------

// the access bits of the user on this server, 0 when the user has no access
qboolean RS_DataAdminBits( int userid, int serverId, unsigned int *bits, rs_err_t *err );
// one entry of the admin log
qboolean RS_DataAdminLog( int userid, int serverId, int accessId, const char *parameter, rs_err_t *err );


// ---- ranks ----------------------------------------------------------------
//
// Ruleset = (map, physic, mode) as the API ranks it: physic is 0
// (vq3) or 1 (cpm), mode -1 and 0 are both "run" and one ruleset, 1..7 stay
// separate, only visible records count.  rank = 1 + the number of
// visible records of the ruleset with a strictly lower time (competition ranking,
// tied times share the rank).  The map is compared the way the game passes it.

// legacy MAX_LIMIT_LENGTH: the rows of one ranked page
#define RS_DATA_RANK_ROWS		10
// the names of one tie group a reply lists (eight per line)
#define RS_DATA_TIE_MAX			64
// at most this many country codes can appear
#define RS_DATA_COUNTRY_MAX		256

typedef struct rs_rankrow_s {
	int		mstime;
	int		dfrank;			// competition rank inside the ruleset
	int		userid;
	int		timestamp;		// the time the record was stored
	int		defrag_version;	// atoi of the stored defrag version
	char	visname[RS_VISNAME_LEN];
	char	strip_visname[RS_VISNAME_LEN];
	char	country[8];		// country code plus room for a terminator
} rs_rankrow_t;

typedef struct rs_ranklist_s {
	int				count;
	rs_rankrow_t	row[RS_DATA_RANK_ROWS];
} rs_ranklist_s;

typedef struct rs_rankpos_s {
	qboolean	found;			// the player (or the rank asked for) has a visible time in the ruleset
	int			mstime;
	int			dfrank;
	int			count;			// number of visible records of the ruleset
	int			record;			// fastest visible time of the ruleset, 0 when empty
	int			timestamp;
} rs_rankpos_s;

// the player's best visible time with its rank and the size of the ruleset
qboolean RS_DataTimeOf( int userid, const char *map, int physic, int mode, rs_rankpos_s *pos, rs_err_t *err );
// the number of visible rows and the fastest time (0 when empty) of the ruleset
qboolean RS_DataRankStats( const char *map, int physic, int mode, int *count, int *record, rs_err_t *err );
// the rank a time has (or would have) in the ruleset, 1 based
qboolean RS_DataRankOfTime( const char *map, int physic, int mode, int mstime, int *rank, rs_err_t *err );
// the record that occupies <rank> (1 based), the legacy "!rank <number>": a rank
// behind the last record is the last record, a rank no row has shows the tie
// group with the highest rank <= <rank>.  count and record are filled even when
// nothing is found (found false).
qboolean RS_DataRankAt( const char *map, int physic, int mode, int rank, rs_rankpos_s *pos, rs_err_t *err );

typedef struct rs_rankties_s {
	int		count;			// names in the array
	char	visname[RS_DATA_TIE_MAX][RS_VISNAME_LEN];
} rs_rankties_t;

// the players that share <mstime> in the ruleset, oldest record first; a group
// bigger than RS_DATA_TIE_MAX is cut
qboolean RS_DataRankTies( const char *map, int physic, int mode, int mstime, rs_rankties_t *out, rs_err_t *err );

// One page of the ruleset ordered by time (the player list of "!top").  A
// serverId above 0 restricts it to the players that are on that server (the
// legacy "loggedin"), their ranks stay the global ones.  limit is at most
// RS_DATA_RANK_ROWS.
qboolean RS_DataTopList( const char *map, int physic, int mode, int serverId, int startat, int limit,
	rs_ranklist_s *list, rs_err_t *err );

typedef struct rs_topcombined_row_s {
	char	visname[RS_VISNAME_LEN];
	char	strip_visname[RS_VISNAME_LEN];
	char	country[8];
	int		total;			// best vq3 time + best cpm time
	int		timestamp;
	int		dfrank;
} rs_topcombined_row_t;

typedef struct rs_topcombined_s {
	int						count;
	int						record;		// the best sum of the whole list, 0 when it is empty
	rs_topcombined_row_t	row[RS_DATA_RANK_ROWS];
} rs_topcombined_t;

// "vq3+cpm": per player the best time of each physic summed, ordered by the sum
// (ties share the rank).  Only players with a time in both physics are listed.
qboolean RS_DataTopCombined( const char *map, int mode, int startat, rs_topcombined_t *out, rs_err_t *err );

typedef struct rs_countrycup_entry_s {
	char	code[8];		// upper case
	int		rank[3];		// the global ranks of the three best records of the country
} rs_countrycup_entry_t;

typedef struct rs_countrycup_s {
	int						count;
	rs_countrycup_entry_t	entry[RS_DATA_COUNTRY_MAX];
} rs_countrycup_t;

// The country cup of the ruleset: every country that holds at least three
// records, with the ranks of its three best ones, in no particular order.
qboolean RS_DataCountryCup( const char *map, int physic, int mode, rs_countrycup_t *out, rs_err_t *err );

// The newest records, one page (the "!rankings" list).  mapLike is a map name
// fragment, empty = every map.  ruleset false lists every physic and mode.
// The rank and the size of the ruleset of every row are filled in.
typedef struct rs_feedrow_s {
	int		timestamp;
	int		mstime;
	int		physic;
	int		mode;
	int		dfrank;
	int		count;
	char	map[RS_DATA_MAP_LEN];
	char	visname[RS_VISNAME_LEN];
	char	strip_visname[RS_VISNAME_LEN];
} rs_feedrow_t;

qboolean RS_DataRecordsFeed( const char *mapLike, qboolean ruleset, int physic, int mode, int startat,
	rs_feedrow_t *rows, int *count, int limit, rs_err_t *err );

// the "!popular" statistics over the record history
typedef enum {
	RS_POPULAR_MAP = 0,
	RS_POPULAR_PLAYER,
	RS_POPULAR_COUNTRY,
	RS_POPULAR_MODE
} rs_popular_kind_t;

typedef struct rs_popularreq_s {
	rs_popular_kind_t	kind;
	int					days;		// 0 = all time
	qboolean			ctf;		// the game modes only (mode > 0)
	qboolean			ruleset;	// restrict to (physic, mode); the MODE kind only uses the physic
	int					physic;
	int					mode;
	int					startat;
} rs_popularreq_t;

typedef struct rs_popularrow_s {
	char	name[RS_VISNAME_LEN];		// map, visname or country; MODE: empty
	char	detail[RS_VISNAME_LEN];		// PLAYER: strip_visname
	int		count;
	int		physic;						// MODE only
	int		mode;						// MODE only
} rs_popularrow_t;

qboolean RS_DataPopular( const rs_popularreq_t *req, rs_popularrow_t *rows, int *count, int limit, rs_err_t *err );

// the newest maps of the map catalogue (the "!recent" list)
typedef struct rs_recentmap_s {
	char	name[RS_DATA_MAP_LEN];
	char	longname[RS_DATA_MAP_LEN * 2];
	char	author[RS_DATA_MAP_LEN * 2];
} rs_recentmap_t;

qboolean RS_DataRecentMaps( int startat, rs_recentmap_t *rows, int *count, int limit, rs_err_t *err );

// "!compare": the maps two players both have a time on
typedef enum {
	RS_COMPARE_ORDER_NEWEST = 0,	// the pair with the newest record first
	RS_COMPARE_ORDER_BEST,			// smallest difference of player 1 to player 2 first
	RS_COMPARE_ORDER_WORST			// largest difference first
} rs_compare_order_t;

typedef struct rs_comparerow_s {
	char	map[RS_DATA_MAP_LEN];
	int		mstime1;
	int		mstime2;
} rs_comparerow_t;

// mapLike is a map name fragment, empty = every map
qboolean RS_DataCompare( int userid1, int userid2, const char *mapLike, int physic, int mode,
	rs_compare_order_t order, int startat, rs_comparerow_t *rows, int *count, int limit, rs_err_t *err );


// ---- records --------------------------------------------------------------

#define RS_DATA_RECORD_NAME_LEN	60		// legacy record_params.name[60]
// 128 bit idempotency id as lower case hex plus the terminator
#define RS_DATA_RECORD_ID_LEN	33

typedef struct rs_record_s {
	int		clientNum;		// game slot of the player, for the server log only, not stored
	int		server_id;
	int		userid;
	int		mstime;
	int		mode;
	int		physic;
	int		defrag_version;
	char	name[RS_DATA_RECORD_NAME_LEN];	// the colored name as printed by the game
	char	map[RS_DATA_RECORD_NAME_LEN];
	char	userinfo[MAX_INFO_STRING];
	// seconds the record waited in the retry queue (set by the delivery, the
	// HTTP backend sends it as age_seconds so the stored time is the time of the
	// run, not of the delivery); 0 = delivered at once
	int		age_seconds;
} rs_record_t;

// what the data side answers to a stored record: the lines every player is
// told (the HTTP backend: the "announcements" of the answer).  A backend without
// such an answer sets count 0.
#define RS_DATA_ANNOUNCE_MAX	4
#define RS_DATA_ANNOUNCE_LEN	904		// the API cuts a line at 900 characters

typedef struct rs_record_result_s {
	int			count;
	char		line[RS_DATA_ANNOUNCE_MAX][RS_DATA_ANNOUNCE_LEN];
	qboolean	replayed;	// the id was stored before, this is the stored answer
} rs_record_result_t;

// Stores one record (the legacy record insert).  idempotencyId is the 128 bit hex id the domain layer generated for
// the record: a backend that can deduplicate must never store the same id
// twice (the HTTP backend sends it to the API server, which does); a backend that
// cannot deduplicate ignores it.  RS_ERR_UNAVAILABLE means "not stored, try again", every
// other error is final (see rs_record_queue.h).
qboolean RS_DataSubmitRecord( const rs_record_t *rec, const char *idempotencyId, rs_record_result_t *result,
	rs_err_t *err );


// ---- maps -----------------------------------------------------------------

// the words of "!find <map>": the map search text of the player
#define RS_DATA_TERM_LEN		80
// the rows of one "!find" page (legacy MAX_LIMIT_LENGTH)
#define RS_DATA_FIND_ROWS		12
// "+feature"/"-feature" filters of one "!find"; more are ignored
#define RS_DATA_FEATURE_MAX		10
// the maps one "!random" draws at most
#define RS_DATA_RANDOM_MAX		10

// the three bitmasks a map is filtered and described by
typedef enum {
	RS_FEATURE_WEAPONS = 0,
	RS_FEATURE_ITEMS,
	RS_FEATURE_FUNCS
} rs_feature_kind_t;

typedef struct rs_mapfeature_s {
	rs_feature_kind_t	kind;
	int					bit;
	qboolean			exclude;	// "-feature": the map must not have the bit
} rs_mapfeature_t;

typedef struct rs_mapfind_req_s {
	char			term[RS_DATA_TERM_LEN];		// a part of the map name, wildcards are literal
	int				featureCount;
	rs_mapfeature_t	feature[RS_DATA_FEATURE_MAX];
	qboolean		random;			// randomized order instead of "most records first"
	int				startat;
} rs_mapfind_req_t;

typedef struct rs_mapfindrow_s {
	char	map[RS_DATA_MAP_LEN];
	int		records;				// visible records of the map
} rs_mapfindrow_t;

typedef struct rs_mapfind_s {
	int				total;			// distinct maps that match, 0 = none (no page is read then)
	int				count;			// rows of the page, at most RS_DATA_FIND_ROWS
	rs_mapfindrow_t	row[RS_DATA_FIND_ROWS];
} rs_mapfind_t;

// The maps with a visible record whose name contains the term and that have
// (or have not) the feature bits, one page, most records first.
qboolean RS_DataMapFind( const rs_mapfind_req_t *req, rs_mapfind_t *out, rs_err_t *err );

typedef struct rs_mapdesc_s {
	qboolean	found;
	char		name[RS_DATA_MAP_LEN];
	char		longname[RS_DATA_MAP_LEN * 2];
	char		author[RS_DATA_MAP_LEN * 2];
	int			weapons;		// bitmasks, see rs_feature_kind_t
	int			items;
	int			funcs;
	char		created[32];	// when the pk3 was added, "" = unknown
} rs_mapinfo_t;

qboolean RS_DataMapInfo( const char *map, rs_mapinfo_t *out, rs_err_t *err );

// The rating block of a map, as the API server shows it.  The numbers are display
// text on purpose: the average is a decimal and the legacy block printed
// it the way the old system formatted it.
typedef struct rs_maprates_s {
	qboolean	found;
	char		ratecount[16];
	char		rateavg[16];
	char		skillcount[16];
	char		skillavg[16];
} rs_maprates_t;

qboolean RS_DataMapRates( const char *map, rs_maprates_t *out, rs_err_t *err );

typedef enum {
	RS_RATE_NOMAP = 0,	// the map is not in the catalogue
	RS_RATE_ALREADY,	// this address voted for the map in the last 24 hours
	RS_RATE_VOTED		// the vote is stored
} rs_rate_outcome_t;

typedef struct rs_maprate_s {
	rs_rate_outcome_t	outcome;
	rs_maprates_t		rates;	// the block after the vote (ALREADY and VOTED)
} rs_maprate_t;

// One vote of 1..5 for the map (or for its skill when skill is set) of the
// address; the address votes once per map and day.
qboolean RS_DataMapRate( const char *map, qboolean skill, int value, const char *addr,
	rs_maprate_t *out, rs_err_t *err );

typedef struct rs_maprandom_req_s {
	int			physic;		// -1 = every physics
	int			mode;		// -1 = every mode of the physics
	qboolean	ctf;		// every mode but run
	int			limit;		// 1..RS_DATA_RANDOM_MAX
} rs_maprandom_req_t;

typedef struct rs_maprandom_s {
	int				count;
	rs_mapfindrow_t	row[RS_DATA_RANDOM_MAX];
} rs_maprandom_t;

// Random maps of the catalogue that have a visible record of the ruleset, with
// the number of those records; a map without a record is never returned.
qboolean RS_DataMapRandom( const rs_maprandom_req_t *req, rs_maprandom_t *out, rs_err_t *err );


// ---- servers --------------------------------------------------------------

// the servers one "!servers" lists and the players of one server
#define RS_DATA_SERVERS_MAX			128
#define RS_DATA_SERVER_PLAYERS_MAX	64
// "ip" or "ip:port"
#define RS_DATA_ADDRESS_LEN			64

typedef struct rs_serverrow_s {
	int		server_id;
	char	name[RS_VISNAME_LEN];		// colored
	char	map[RS_DATA_MAP_LEN];
	char	address[RS_DATA_ADDRESS_LEN];
	int		players;
} rs_serverrow_t;

typedef struct rs_serverlist_s {
	int				count;
	rs_serverrow_t	row[RS_DATA_SERVERS_MAX];
} rs_serverlist_t;

// the servers that report a status, most players first
qboolean RS_DataServerList( rs_serverlist_t *out, rs_err_t *err );

typedef struct rs_serverplayer_s {
	char		name[RS_VISNAME_LEN];	// colored
	qboolean	loggedIn;
	qboolean	spectator;
	int			mstime;
} rs_serverplayer_t;

typedef struct rs_serverstatus_s {
	qboolean			found;			// the server has a status row
	char				name[RS_VISNAME_LEN];
	char				map[RS_DATA_MAP_LEN];
	char				address[RS_DATA_ADDRESS_LEN];
	int					curPlayers;
	int					speedAward;		// ups, 0 = none
	char				speedAwardName[RS_VISNAME_LEN];
	int					playerCount;
	rs_serverplayer_t	player[RS_DATA_SERVER_PLAYERS_MAX];	// fastest timer first
} rs_serverstatus_t;

qboolean RS_DataServerStatus( int serverId, rs_serverstatus_t *out, rs_err_t *err );

// the players that are identified on a server (serverId 0: on every server)
#define RS_DATA_WHO_ROWS	RS_DATA_PAGE_MAX

typedef struct rs_whorow_s {
	int		server_id;
	int		userid;
	char	visname[RS_VISNAME_LEN];
	char	name_colors[RS_VISNAME_LEN];	// the colored in-game name
	char	strip_visname[RS_VISNAME_LEN];
} rs_whorow_t;

qboolean RS_DataWho( int serverId, int startat, rs_whorow_t *rows, int *count, int limit, rs_err_t *err );


// ---- backend life cycle ---------------------------------------------------
//
// Main thread: Init at process start (qfalse = the backend cannot work at all),
// Frame every server frame, Shutdown at process exit.  The worker threads call
// ThreadInit once before the first data call and ThreadEnd before they exit.

qboolean RS_DataInit( void );
void RS_DataShutdown( void );
void RS_DataFrame( void );
void RS_DataThreadInit( void );
void RS_DataThreadEnd( void );

// main thread, for rs_status: the backend is in an outage and for how long
qboolean RS_DataIsDown( void );
int RS_DataDownSeconds( void );

// worker thread, for rs_dbtest: the version string of the backend
qboolean RS_DataPing( char *version, int size, rs_err_t *err );

// ---- what only the backend knows (main thread) -----------------------------

// the name of the backend of this process (cvar rs_data_backend)
const char *RS_DataBackendName( void );
// the backend has what it needs to start; the record system is inactive otherwise
qboolean RS_DataUsable( void );
// the server id of the record system, 0 until the backend knows one
int RS_DataServerId( void );
// every map start and every frame, after the data layer's own
void RS_DataMapStart( void );
void RS_DataStatusFrame( void );
// rs_status: the backend's own lines
void RS_DataStatusPrint( void );
// file name of the cheat log in the mod directory, qfalse = no cheat log
qboolean RS_DataCheatLogName( char *name, int size );
// rs_dbtest prints "rs_dbtest: <label> = <version string of the backend>"
const char *RS_DataPingLabel( void );

// error helpers for the backends
void RS_ErrClear( rs_err_t *err );
void RS_ErrSet( rs_err_t *err, rs_errcode_t code, const char *text );

#endif // RS_DATA_H
