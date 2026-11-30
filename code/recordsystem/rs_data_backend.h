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
// rs_data_backend.h -- the backends behind rs_data.h
//
// rs_data.c forwards every RS_Data*() call of the data layer (rs_data.h) to the
// backend that was chosen at start (cvar rs_data_backend).  A backend is one
// rs_data_backend_t: a name, the functions of rs_data.h, and a few hooks for
// what only the backend knows (is it configured, which server id, what to print
// in rs_status).  Commands and the core never include this file.
//
// The backends of this tree: "http" (rs_data_http.c, the in-game API of the
// API server) and "null" (rs_data_null.c, answers every call with "unavailable").
// A new backend is one new source file that defines a const rs_data_backend_t
// and one line in the table of rs_data.c.
//
// One backend per process, chosen on the main thread before the first call and
// never changed afterwards (the cvar is latched), so the worker threads only read
// the pointer.

#ifndef RS_DATA_BACKEND_H
#define RS_DATA_BACKEND_H

#include "rs_data.h"

typedef struct rs_data_backend_s {
	const char	*name;			// value of the cvar rs_data_backend

	// ---- hooks (every one may be NULL except Usable) ----

	// the backend has what it needs to start: no server id is needed for the http
	// backend (the API server assigns it), the null backend is never usable
	qboolean	( *Usable )( void );
	// the server id of the record system, 0 until the backend knows one
	int			( *ServerId )( void );
	// main thread, on every map start and every frame, after the data layer's own
	void		( *MapStart )( void );
	void		( *StatusFrame )( void );
	// rs_status: print the backend's own lines
	void		( *StatusPrint )( void );
	// file name (in the mod directory) of the cheat log, false = no cheat log
	qboolean	( *CheatLogName )( char *name, int size );
	// rs_dbtest prints "rs_dbtest: <pingLabel> = <version string of the backend>"
	const char	*pingLabel;

	// ---- the functions of rs_data.h, in its order ----

	qboolean ( *LoginStart )( const rs_login_start_req_t *req, rs_login_start_res_t *res, rs_err_t *err );
	qboolean ( *LoginCancel )( int serverId, int id, rs_err_t *err );
	qboolean ( *LoginPoll )( int serverId, const int *ids, int count, rs_login_poll_row_t *rows, int *rowCount, int rowsMax, rs_err_t *err );
	qboolean ( *LoginPassword )( const char *username, const char *password, int serverId, rs_login_password_res_t *res, rs_err_t *err );
	qboolean ( *UserTouchLogin )( int serverId, int userid, rs_err_t *err );
	qboolean ( *UserLogout )( int userid, rs_err_t *err );
	qboolean ( *UserFind )( const char *nameOrId, qboolean byId, rs_userlookup_s *out, rs_err_t *err );
	qboolean ( *UserInfo )( int userid, rs_userinfo_t *out, rs_err_t *err );
	qboolean ( *UserStats )( int userid, rs_userstat_t *stats, int *count, int statsMax, rs_err_t *err );
	qboolean ( *UserMapList )( int userid, int physic, int mode, rs_userlist_t kind, int startat, rs_usermaprow_t *rows, int *count, int limit, rs_err_t *err );
	qboolean ( *UserBeaten )( int userid, int physic, int mode, qboolean tied, int startat, rs_userbeatenrow_t *rows, int *count, int limit, rs_err_t *err );
	qboolean ( *UserHistory )( int userid, const char *map, int physic, int mode, int startat, int limit, rs_userhistory_t *out, rs_err_t *err );
	qboolean ( *UserAliases )( int userid, int startat, rs_useralias_t *rows, int *count, int limit, rs_err_t *err );
	qboolean ( *AdminBits )( int userid, int serverId, unsigned int *bits, rs_err_t *err );
	qboolean ( *AdminLog )( int userid, int serverId, int accessId, const char *parameter, rs_err_t *err );
	qboolean ( *TimeOf )( int userid, const char *map, int physic, int mode, rs_rankpos_s *pos, rs_err_t *err );
	qboolean ( *RankStats )( const char *map, int physic, int mode, int *count, int *record, rs_err_t *err );
	qboolean ( *RankOfTime )( const char *map, int physic, int mode, int mstime, int *rank, rs_err_t *err );
	qboolean ( *RankAt )( const char *map, int physic, int mode, int rank, rs_rankpos_s *pos, rs_err_t *err );
	qboolean ( *RankTies )( const char *map, int physic, int mode, int mstime, rs_rankties_t *out, rs_err_t *err );
	qboolean ( *TopList )( const char *map, int physic, int mode, int serverId, int startat, int limit, rs_ranklist_s *list, rs_err_t *err );
	qboolean ( *TopCombined )( const char *map, int mode, int startat, rs_topcombined_t *out, rs_err_t *err );
	qboolean ( *CountryCup )( const char *map, int physic, int mode, rs_countrycup_t *out, rs_err_t *err );
	qboolean ( *RecordsFeed )( const char *mapLike, qboolean ruleset, int physic, int mode, int startat, rs_feedrow_t *rows, int *count, int limit, rs_err_t *err );
	qboolean ( *Popular )( const rs_popularreq_t *req, rs_popularrow_t *rows, int *count, int limit, rs_err_t *err );
	qboolean ( *RecentMaps )( int startat, rs_recentmap_t *rows, int *count, int limit, rs_err_t *err );
	qboolean ( *Compare )( int userid1, int userid2, const char *mapLike, int physic, int mode, rs_compare_order_t order, int startat, rs_comparerow_t *rows, int *count, int limit, rs_err_t *err );
	qboolean ( *SubmitRecord )( const rs_record_t *rec, const char *idempotencyId, rs_record_result_t *result, rs_err_t *err );
	qboolean ( *MapFind )( const rs_mapfind_req_t *req, rs_mapfind_t *out, rs_err_t *err );
	qboolean ( *MapInfo )( const char *map, rs_mapinfo_t *out, rs_err_t *err );
	qboolean ( *MapRates )( const char *map, rs_maprates_t *out, rs_err_t *err );
	qboolean ( *MapRate )( const char *map, qboolean skill, int value, const char *addr, rs_maprate_t *out, rs_err_t *err );
	qboolean ( *MapRandom )( const rs_maprandom_req_t *req, rs_maprandom_t *out, rs_err_t *err );
	qboolean ( *ServerList )( rs_serverlist_t *out, rs_err_t *err );
	qboolean ( *ServerStatus )( int serverId, rs_serverstatus_t *out, rs_err_t *err );
	qboolean ( *Who )( int serverId, int startat, rs_whorow_t *rows, int *count, int limit, rs_err_t *err );
	qboolean ( *Init )( void );
	void ( *Shutdown )( void );
	void ( *Frame )( void );
	void ( *ThreadInit )( void );
	void ( *ThreadEnd )( void );
	qboolean ( *IsDown )( void );
	int ( *DownSeconds )( void );
	qboolean ( *Ping )( char *version, int size, rs_err_t *err );
} rs_data_backend_t;


// ---- the backends of this tree (the table is in rs_data.c) ----

extern const rs_data_backend_t	rs_data_backend_null;
extern const rs_data_backend_t	rs_data_backend_http;

// the cvar rs_data_backend has this value unless it is set
#define RS_DATA_BACKEND_DEFAULT		"http"

// Main thread, before RS_DataInit(): choose the backend by its name (case does not
// matter).  An unknown name is reported on the console and the default is used.
void RS_DataSelectBackend( const char *name );

// the backend of this process
const rs_data_backend_t *RS_DataBackend( void );


// ---- the http backend (rs_data_http.c), also called directly by its unit tests ----

qboolean RS_HttpDataLoginStart( const rs_login_start_req_t *req, rs_login_start_res_t *res, rs_err_t *err );
qboolean RS_HttpDataLoginCancel( int serverId, int id, rs_err_t *err );
qboolean RS_HttpDataLoginPoll( int serverId, const int *ids, int count, rs_login_poll_row_t *rows, int *rowCount, int rowsMax, rs_err_t *err );
qboolean RS_HttpDataLoginPassword( const char *username, const char *password, int serverId, rs_login_password_res_t *res, rs_err_t *err );
qboolean RS_HttpDataUserTouchLogin( int serverId, int userid, rs_err_t *err );
qboolean RS_HttpDataUserLogout( int userid, rs_err_t *err );
qboolean RS_HttpDataUserFind( const char *nameOrId, qboolean byId, rs_userlookup_s *out, rs_err_t *err );
qboolean RS_HttpDataUserInfo( int userid, rs_userinfo_t *out, rs_err_t *err );
qboolean RS_HttpDataUserStats( int userid, rs_userstat_t *stats, int *count, int statsMax, rs_err_t *err );
qboolean RS_HttpDataUserMapList( int userid, int physic, int mode, rs_userlist_t kind, int startat, rs_usermaprow_t *rows, int *count, int limit, rs_err_t *err );
qboolean RS_HttpDataUserBeaten( int userid, int physic, int mode, qboolean tied, int startat, rs_userbeatenrow_t *rows, int *count, int limit, rs_err_t *err );
qboolean RS_HttpDataUserHistory( int userid, const char *map, int physic, int mode, int startat, int limit, rs_userhistory_t *out, rs_err_t *err );
qboolean RS_HttpDataUserAliases( int userid, int startat, rs_useralias_t *rows, int *count, int limit, rs_err_t *err );
qboolean RS_HttpDataAdminBits( int userid, int serverId, unsigned int *bits, rs_err_t *err );
qboolean RS_HttpDataAdminLog( int userid, int serverId, int accessId, const char *parameter, rs_err_t *err );
qboolean RS_HttpDataTimeOf( int userid, const char *map, int physic, int mode, rs_rankpos_s *pos, rs_err_t *err );
qboolean RS_HttpDataRankStats( const char *map, int physic, int mode, int *count, int *record, rs_err_t *err );
qboolean RS_HttpDataRankOfTime( const char *map, int physic, int mode, int mstime, int *rank, rs_err_t *err );
qboolean RS_HttpDataRankAt( const char *map, int physic, int mode, int rank, rs_rankpos_s *pos, rs_err_t *err );
qboolean RS_HttpDataRankTies( const char *map, int physic, int mode, int mstime, rs_rankties_t *out, rs_err_t *err );
qboolean RS_HttpDataTopList( const char *map, int physic, int mode, int serverId, int startat, int limit, rs_ranklist_s *list, rs_err_t *err );
qboolean RS_HttpDataTopCombined( const char *map, int mode, int startat, rs_topcombined_t *out, rs_err_t *err );
qboolean RS_HttpDataCountryCup( const char *map, int physic, int mode, rs_countrycup_t *out, rs_err_t *err );
qboolean RS_HttpDataRecordsFeed( const char *mapLike, qboolean ruleset, int physic, int mode, int startat, rs_feedrow_t *rows, int *count, int limit, rs_err_t *err );
qboolean RS_HttpDataPopular( const rs_popularreq_t *req, rs_popularrow_t *rows, int *count, int limit, rs_err_t *err );
qboolean RS_HttpDataRecentMaps( int startat, rs_recentmap_t *rows, int *count, int limit, rs_err_t *err );
qboolean RS_HttpDataCompare( int userid1, int userid2, const char *mapLike, int physic, int mode, rs_compare_order_t order, int startat, rs_comparerow_t *rows, int *count, int limit, rs_err_t *err );
qboolean RS_HttpDataSubmitRecord( const rs_record_t *rec, const char *idempotencyId, rs_record_result_t *result, rs_err_t *err );
qboolean RS_HttpDataMapFind( const rs_mapfind_req_t *req, rs_mapfind_t *out, rs_err_t *err );
qboolean RS_HttpDataMapInfo( const char *map, rs_mapinfo_t *out, rs_err_t *err );
qboolean RS_HttpDataMapRates( const char *map, rs_maprates_t *out, rs_err_t *err );
qboolean RS_HttpDataMapRate( const char *map, qboolean skill, int value, const char *addr, rs_maprate_t *out, rs_err_t *err );
qboolean RS_HttpDataMapRandom( const rs_maprandom_req_t *req, rs_maprandom_t *out, rs_err_t *err );
qboolean RS_HttpDataServerList( rs_serverlist_t *out, rs_err_t *err );
qboolean RS_HttpDataServerStatus( int serverId, rs_serverstatus_t *out, rs_err_t *err );
qboolean RS_HttpDataWho( int serverId, int startat, rs_whorow_t *rows, int *count, int limit, rs_err_t *err );
qboolean RS_HttpDataInit( void );
void RS_HttpDataShutdown( void );
void RS_HttpDataFrame( void );
void RS_HttpDataThreadInit( void );
void RS_HttpDataThreadEnd( void );
qboolean RS_HttpDataIsDown( void );
int RS_HttpDataDownSeconds( void );
qboolean RS_HttpDataPing( char *version, int size, rs_err_t *err );

#endif // RS_DATA_BACKEND_H
