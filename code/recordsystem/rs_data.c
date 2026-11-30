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
// rs_data.c -- the data layer entry points (rs_data.h): every call goes to the
// backend that was selected at start, see rs_data_backend.h
//
// One backend per process, chosen on the main thread before the first call and
// never changed afterwards (the cvar is latched), so the worker threads only read
// the pointer.

#include "rs_local.h"
#include "rs_data.h"
#include "rs_data_backend.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// All backends of this build.  A new backend is one line here and its
// rs_data_backend_t in its own source file.
static const rs_data_backend_t *const rs_data_backends[] = {
	&rs_data_backend_http,
	&rs_data_backend_null,
};

// until RS_DataSelectBackend() ran every call is answered with "unavailable"
static const rs_data_backend_t	*rs_data_active = &rs_data_backend_null;


void RS_DataSelectBackend( const char *name ) {
	size_t	i;

	for ( i = 0; i < ARRAY_LEN( rs_data_backends ); i++ ) {
		if ( !Q_stricmp( name, rs_data_backends[i]->name ) ) {
			rs_data_active = rs_data_backends[i];
			return;
		}
	}

	Com_Printf( "^1RecordSystem: unknown rs_data_backend '%s', using %s^7\n", name, RS_DATA_BACKEND_DEFAULT );
	for ( i = 0; i < ARRAY_LEN( rs_data_backends ); i++ ) {
		if ( !Q_stricmp( RS_DATA_BACKEND_DEFAULT, rs_data_backends[i]->name ) ) {
			rs_data_active = rs_data_backends[i];
			return;
		}
	}
}


const rs_data_backend_t *RS_DataBackend( void ) {
	return rs_data_active;
}


const char *RS_DataBackendName( void ) {
	return rs_data_active->name;
}


// ---- what only the backend knows ----

qboolean RS_DataUsable( void ) {
	return rs_data_active->Usable();
}


int RS_DataServerId( void ) {
	return rs_data_active->ServerId != NULL ? rs_data_active->ServerId() : 0;
}


void RS_DataMapStart( void ) {
	if ( rs_data_active->MapStart != NULL ) {
		rs_data_active->MapStart();
	}
}


void RS_DataStatusFrame( void ) {
	if ( rs_data_active->StatusFrame != NULL ) {
		rs_data_active->StatusFrame();
	}
}


void RS_DataStatusPrint( void ) {
	if ( rs_data_active->StatusPrint != NULL ) {
		rs_data_active->StatusPrint();
	}
}


qboolean RS_DataCheatLogName( char *name, int size ) {
	return rs_data_active->CheatLogName != NULL && rs_data_active->CheatLogName( name, size );
}


const char *RS_DataPingLabel( void ) {
	return rs_data_active->pingLabel;
}


// ---- the functions of rs_data.h ----

qboolean RS_DataLoginStart( const rs_login_start_req_t *req, rs_login_start_res_t *res, rs_err_t *err ) {
	return rs_data_active->LoginStart( req, res, err );
}


qboolean RS_DataLoginCancel( int serverId, int id, rs_err_t *err ) {
	return rs_data_active->LoginCancel( serverId, id, err );
}


qboolean RS_DataLoginPoll( int serverId, const int *ids, int count, rs_login_poll_row_t *rows, int *rowCount, int rowsMax, rs_err_t *err ) {
	return rs_data_active->LoginPoll( serverId, ids, count, rows, rowCount, rowsMax, err );
}


qboolean RS_DataLoginPassword( const char *username, const char *password, int serverId, rs_login_password_res_t *res, rs_err_t *err ) {
	return rs_data_active->LoginPassword( username, password, serverId, res, err );
}


qboolean RS_DataUserTouchLogin( int serverId, int userid, rs_err_t *err ) {
	return rs_data_active->UserTouchLogin( serverId, userid, err );
}


qboolean RS_DataUserLogout( int userid, rs_err_t *err ) {
	return rs_data_active->UserLogout( userid, err );
}


qboolean RS_DataUserFind( const char *nameOrId, qboolean byId, rs_userlookup_s *out, rs_err_t *err ) {
	return rs_data_active->UserFind( nameOrId, byId, out, err );
}


qboolean RS_DataUserInfo( int userid, rs_userinfo_t *out, rs_err_t *err ) {
	return rs_data_active->UserInfo( userid, out, err );
}


qboolean RS_DataUserStats( int userid, rs_userstat_t *stats, int *count, int statsMax, rs_err_t *err ) {
	return rs_data_active->UserStats( userid, stats, count, statsMax, err );
}


qboolean RS_DataUserMapList( int userid, int physic, int mode, rs_userlist_t kind, int startat, rs_usermaprow_t *rows, int *count, int limit, rs_err_t *err ) {
	return rs_data_active->UserMapList( userid, physic, mode, kind, startat, rows, count, limit, err );
}


qboolean RS_DataUserBeaten( int userid, int physic, int mode, qboolean tied, int startat, rs_userbeatenrow_t *rows, int *count, int limit, rs_err_t *err ) {
	return rs_data_active->UserBeaten( userid, physic, mode, tied, startat, rows, count, limit, err );
}


qboolean RS_DataUserHistory( int userid, const char *map, int physic, int mode, int startat, int limit, rs_userhistory_t *out, rs_err_t *err ) {
	return rs_data_active->UserHistory( userid, map, physic, mode, startat, limit, out, err );
}


qboolean RS_DataUserAliases( int userid, int startat, rs_useralias_t *rows, int *count, int limit, rs_err_t *err ) {
	return rs_data_active->UserAliases( userid, startat, rows, count, limit, err );
}


qboolean RS_DataAdminBits( int userid, int serverId, unsigned int *bits, rs_err_t *err ) {
	return rs_data_active->AdminBits( userid, serverId, bits, err );
}


qboolean RS_DataAdminLog( int userid, int serverId, int accessId, const char *parameter, rs_err_t *err ) {
	return rs_data_active->AdminLog( userid, serverId, accessId, parameter, err );
}


qboolean RS_DataTimeOf( int userid, const char *map, int physic, int mode, rs_rankpos_s *pos, rs_err_t *err ) {
	return rs_data_active->TimeOf( userid, map, physic, mode, pos, err );
}


qboolean RS_DataRankStats( const char *map, int physic, int mode, int *count, int *record, rs_err_t *err ) {
	return rs_data_active->RankStats( map, physic, mode, count, record, err );
}


qboolean RS_DataRankOfTime( const char *map, int physic, int mode, int mstime, int *rank, rs_err_t *err ) {
	return rs_data_active->RankOfTime( map, physic, mode, mstime, rank, err );
}


qboolean RS_DataRankAt( const char *map, int physic, int mode, int rank, rs_rankpos_s *pos, rs_err_t *err ) {
	return rs_data_active->RankAt( map, physic, mode, rank, pos, err );
}


qboolean RS_DataRankTies( const char *map, int physic, int mode, int mstime, rs_rankties_t *out, rs_err_t *err ) {
	return rs_data_active->RankTies( map, physic, mode, mstime, out, err );
}


qboolean RS_DataTopList( const char *map, int physic, int mode, int serverId, int startat, int limit, rs_ranklist_s *list, rs_err_t *err ) {
	return rs_data_active->TopList( map, physic, mode, serverId, startat, limit, list, err );
}


qboolean RS_DataTopCombined( const char *map, int mode, int startat, rs_topcombined_t *out, rs_err_t *err ) {
	return rs_data_active->TopCombined( map, mode, startat, out, err );
}


qboolean RS_DataCountryCup( const char *map, int physic, int mode, rs_countrycup_t *out, rs_err_t *err ) {
	return rs_data_active->CountryCup( map, physic, mode, out, err );
}


qboolean RS_DataRecordsFeed( const char *mapLike, qboolean ruleset, int physic, int mode, int startat, rs_feedrow_t *rows, int *count, int limit, rs_err_t *err ) {
	return rs_data_active->RecordsFeed( mapLike, ruleset, physic, mode, startat, rows, count, limit, err );
}


qboolean RS_DataPopular( const rs_popularreq_t *req, rs_popularrow_t *rows, int *count, int limit, rs_err_t *err ) {
	return rs_data_active->Popular( req, rows, count, limit, err );
}


qboolean RS_DataRecentMaps( int startat, rs_recentmap_t *rows, int *count, int limit, rs_err_t *err ) {
	return rs_data_active->RecentMaps( startat, rows, count, limit, err );
}


qboolean RS_DataCompare( int userid1, int userid2, const char *mapLike, int physic, int mode, rs_compare_order_t order, int startat, rs_comparerow_t *rows, int *count, int limit, rs_err_t *err ) {
	return rs_data_active->Compare( userid1, userid2, mapLike, physic, mode, order, startat, rows, count, limit, err );
}


qboolean RS_DataSubmitRecord( const rs_record_t *rec, const char *idempotencyId, rs_record_result_t *result, rs_err_t *err ) {
	return rs_data_active->SubmitRecord( rec, idempotencyId, result, err );
}


qboolean RS_DataMapFind( const rs_mapfind_req_t *req, rs_mapfind_t *out, rs_err_t *err ) {
	return rs_data_active->MapFind( req, out, err );
}


qboolean RS_DataMapInfo( const char *map, rs_mapinfo_t *out, rs_err_t *err ) {
	return rs_data_active->MapInfo( map, out, err );
}


qboolean RS_DataMapRates( const char *map, rs_maprates_t *out, rs_err_t *err ) {
	return rs_data_active->MapRates( map, out, err );
}


qboolean RS_DataMapRate( const char *map, qboolean skill, int value, const char *addr, rs_maprate_t *out, rs_err_t *err ) {
	return rs_data_active->MapRate( map, skill, value, addr, out, err );
}


qboolean RS_DataMapRandom( const rs_maprandom_req_t *req, rs_maprandom_t *out, rs_err_t *err ) {
	return rs_data_active->MapRandom( req, out, err );
}


qboolean RS_DataServerList( rs_serverlist_t *out, rs_err_t *err ) {
	return rs_data_active->ServerList( out, err );
}


qboolean RS_DataServerStatus( int serverId, rs_serverstatus_t *out, rs_err_t *err ) {
	return rs_data_active->ServerStatus( serverId, out, err );
}


qboolean RS_DataWho( int serverId, int startat, rs_whorow_t *rows, int *count, int limit, rs_err_t *err ) {
	return rs_data_active->Who( serverId, startat, rows, count, limit, err );
}


qboolean RS_DataInit( void ) {
	return rs_data_active->Init();
}


void RS_DataShutdown( void ) {
	rs_data_active->Shutdown();
}


void RS_DataFrame( void ) {
	rs_data_active->Frame();
}


void RS_DataThreadInit( void ) {
	rs_data_active->ThreadInit();
}


void RS_DataThreadEnd( void ) {
	rs_data_active->ThreadEnd();
}


qboolean RS_DataIsDown( void ) {
	return rs_data_active->IsDown();
}


int RS_DataDownSeconds( void ) {
	return rs_data_active->DownSeconds();
}


qboolean RS_DataPing( char *version, int size, rs_err_t *err ) {
	return rs_data_active->Ping( version, size, err );
}


#endif // USE_RECORDSYSTEM && DEDICATED
