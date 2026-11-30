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
// rs_data_null.c -- the data layer backend that has no data: every call fails with
// RS_ERR_UNAVAILABLE.  It is the backend before one is selected, and the one to
// run the game without any record system service (rs_data_backend null).  It is
// never usable, so the record system stays inactive with it.

#include "rs_local.h"
#include "rs_data.h"
#include "rs_data_backend.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// the stubs ignore their arguments on purpose
#if defined( __clang__ ) || defined( __GNUC__ )
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif

static qboolean RS_NullFail( rs_err_t *err ) {
	RS_ErrSet( err, RS_ERR_UNAVAILABLE, "no data backend selected" );
	return qfalse;
}

// every function of the data layer that reports an error through err
#define RS_NULL_FN( fn, ... )	static qboolean RS_NullData##fn( __VA_ARGS__ ) { return RS_NullFail( err ); }

RS_NULL_FN( LoginStart, const rs_login_start_req_t *req, rs_login_start_res_t *res, rs_err_t *err )
RS_NULL_FN( LoginCancel, int serverId, int id, rs_err_t *err )
RS_NULL_FN( LoginPoll, int serverId, const int *ids, int count, rs_login_poll_row_t *rows, int *rowCount, int rowsMax, rs_err_t *err )
RS_NULL_FN( LoginPassword, const char *username, const char *password, int serverId, rs_login_password_res_t *res, rs_err_t *err )
RS_NULL_FN( UserTouchLogin, int serverId, int userid, rs_err_t *err )
RS_NULL_FN( UserLogout, int userid, rs_err_t *err )
RS_NULL_FN( UserFind, const char *nameOrId, qboolean byId, rs_userlookup_s *out, rs_err_t *err )
RS_NULL_FN( UserInfo, int userid, rs_userinfo_t *out, rs_err_t *err )
RS_NULL_FN( UserStats, int userid, rs_userstat_t *stats, int *count, int statsMax, rs_err_t *err )
RS_NULL_FN( UserMapList, int userid, int physic, int mode, rs_userlist_t kind, int startat, rs_usermaprow_t *rows, int *count, int limit, rs_err_t *err )
RS_NULL_FN( UserBeaten, int userid, int physic, int mode, qboolean tied, int startat, rs_userbeatenrow_t *rows, int *count, int limit, rs_err_t *err )
RS_NULL_FN( UserHistory, int userid, const char *map, int physic, int mode, int startat, int limit, rs_userhistory_t *out, rs_err_t *err )
RS_NULL_FN( UserAliases, int userid, int startat, rs_useralias_t *rows, int *count, int limit, rs_err_t *err )
RS_NULL_FN( AdminBits, int userid, int serverId, unsigned int *bits, rs_err_t *err )
RS_NULL_FN( AdminLog, int userid, int serverId, int accessId, const char *parameter, rs_err_t *err )
RS_NULL_FN( TimeOf, int userid, const char *map, int physic, int mode, rs_rankpos_s *pos, rs_err_t *err )
RS_NULL_FN( RankStats, const char *map, int physic, int mode, int *count, int *record, rs_err_t *err )
RS_NULL_FN( RankOfTime, const char *map, int physic, int mode, int mstime, int *rank, rs_err_t *err )
RS_NULL_FN( RankAt, const char *map, int physic, int mode, int rank, rs_rankpos_s *pos, rs_err_t *err )
RS_NULL_FN( RankTies, const char *map, int physic, int mode, int mstime, rs_rankties_t *out, rs_err_t *err )
RS_NULL_FN( TopList, const char *map, int physic, int mode, int serverId, int startat, int limit, rs_ranklist_s *list, rs_err_t *err )
RS_NULL_FN( TopCombined, const char *map, int mode, int startat, rs_topcombined_t *out, rs_err_t *err )
RS_NULL_FN( CountryCup, const char *map, int physic, int mode, rs_countrycup_t *out, rs_err_t *err )
RS_NULL_FN( RecordsFeed, const char *mapLike, qboolean ruleset, int physic, int mode, int startat, rs_feedrow_t *rows, int *count, int limit, rs_err_t *err )
RS_NULL_FN( Popular, const rs_popularreq_t *req, rs_popularrow_t *rows, int *count, int limit, rs_err_t *err )
RS_NULL_FN( RecentMaps, int startat, rs_recentmap_t *rows, int *count, int limit, rs_err_t *err )
RS_NULL_FN( Compare, int userid1, int userid2, const char *mapLike, int physic, int mode, rs_compare_order_t order, int startat, rs_comparerow_t *rows, int *count, int limit, rs_err_t *err )
RS_NULL_FN( SubmitRecord, const rs_record_t *rec, const char *idempotencyId, rs_record_result_t *result, rs_err_t *err )
RS_NULL_FN( MapFind, const rs_mapfind_req_t *req, rs_mapfind_t *out, rs_err_t *err )
RS_NULL_FN( MapInfo, const char *map, rs_mapinfo_t *out, rs_err_t *err )
RS_NULL_FN( MapRates, const char *map, rs_maprates_t *out, rs_err_t *err )
RS_NULL_FN( MapRate, const char *map, qboolean skill, int value, const char *addr, rs_maprate_t *out, rs_err_t *err )
RS_NULL_FN( MapRandom, const rs_maprandom_req_t *req, rs_maprandom_t *out, rs_err_t *err )
RS_NULL_FN( ServerList, rs_serverlist_t *out, rs_err_t *err )
RS_NULL_FN( ServerStatus, int serverId, rs_serverstatus_t *out, rs_err_t *err )
RS_NULL_FN( Who, int serverId, int startat, rs_whorow_t *rows, int *count, int limit, rs_err_t *err )
RS_NULL_FN( Ping, char *version, int size, rs_err_t *err )


static qboolean RS_NullDataUsable( void ) {
	return qfalse;
}


static qboolean RS_NullDataInit( void ) {
	return qfalse;
}


static void RS_NullDataVoid( void ) {
}


static qboolean RS_NullDataIsDown( void ) {
	return qtrue;
}


static int RS_NullDataDownSeconds( void ) {
	return 0;
}


const rs_data_backend_t rs_data_backend_null = {
	.name			= "null",
	.Usable			= RS_NullDataUsable,
	.pingLabel		= "no backend",

	.LoginStart		= RS_NullDataLoginStart,
	.LoginCancel	= RS_NullDataLoginCancel,
	.LoginPoll		= RS_NullDataLoginPoll,
	.LoginPassword	= RS_NullDataLoginPassword,
	.UserTouchLogin	= RS_NullDataUserTouchLogin,
	.UserLogout		= RS_NullDataUserLogout,
	.UserFind		= RS_NullDataUserFind,
	.UserInfo		= RS_NullDataUserInfo,
	.UserStats		= RS_NullDataUserStats,
	.UserMapList	= RS_NullDataUserMapList,
	.UserBeaten		= RS_NullDataUserBeaten,
	.UserHistory	= RS_NullDataUserHistory,
	.UserAliases	= RS_NullDataUserAliases,
	.AdminBits		= RS_NullDataAdminBits,
	.AdminLog		= RS_NullDataAdminLog,
	.TimeOf			= RS_NullDataTimeOf,
	.RankStats		= RS_NullDataRankStats,
	.RankOfTime		= RS_NullDataRankOfTime,
	.RankAt			= RS_NullDataRankAt,
	.RankTies		= RS_NullDataRankTies,
	.TopList		= RS_NullDataTopList,
	.TopCombined	= RS_NullDataTopCombined,
	.CountryCup		= RS_NullDataCountryCup,
	.RecordsFeed	= RS_NullDataRecordsFeed,
	.Popular		= RS_NullDataPopular,
	.RecentMaps		= RS_NullDataRecentMaps,
	.Compare		= RS_NullDataCompare,
	.SubmitRecord	= RS_NullDataSubmitRecord,
	.MapFind		= RS_NullDataMapFind,
	.MapInfo		= RS_NullDataMapInfo,
	.MapRates		= RS_NullDataMapRates,
	.MapRate		= RS_NullDataMapRate,
	.MapRandom		= RS_NullDataMapRandom,
	.ServerList		= RS_NullDataServerList,
	.ServerStatus	= RS_NullDataServerStatus,
	.Who			= RS_NullDataWho,
	.Init			= RS_NullDataInit,
	.Shutdown		= RS_NullDataVoid,
	.Frame			= RS_NullDataVoid,
	.ThreadInit		= RS_NullDataVoid,
	.ThreadEnd		= RS_NullDataVoid,
	.IsDown			= RS_NullDataIsDown,
	.DownSeconds	= RS_NullDataDownSeconds,
	.Ping			= RS_NullDataPing,
};

#endif // USE_RECORDSYSTEM && DEDICATED
