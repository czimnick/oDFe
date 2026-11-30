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
// rs_http_curl.c -- the libcurl transport of rs_http.h
//
// One easy handle per worker thread (created on first use, reused for keep-alive,
// freed by RS_HttpCurlThreadEnd()).  Rules: connect timeout 2 s, total timeout
// 5 s, TLS peer and host verification on (TLS 1.2 or newer), the CA file of the
// cvar rs_api_ca when set, no redirects at all (a POST body must never follow a
// redirect to another host), the answer is cut off at RS_HTTP_MAX_RESPONSE, only
// the headers the API needs are sent and no header, token or body is ever logged.

#include "rs_local.h"
#include "rs_http.h"

#include <curl/curl.h>

#include <stdlib.h>
#include <string.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED ) && !defined( RS_HTTP_NO_CURL )

static RS_THREAD_LOCAL CURL	*rs_curl_handle;
static qboolean				rs_curl_global;

typedef struct rs_curl_sink_s {
	char				*data;
	int					size;
	qboolean			tooLarge;
	int					retryAfter;
	long long			dateEpoch;
} rs_curl_sink_t;


qboolean RS_HttpCurlGlobalInit( void ) {
	if ( rs_curl_global ) {
		return qtrue;
	}
	// before any thread exists: curl_global_init is not thread safe
	if ( curl_global_init( CURL_GLOBAL_DEFAULT ) != CURLE_OK ) {
		return qfalse;
	}
	rs_curl_global = qtrue;
	return qtrue;
}


void RS_HttpCurlGlobalCleanup( void ) {
	if ( rs_curl_global ) {
		curl_global_cleanup();
		rs_curl_global = qfalse;
	}
}


void RS_HttpCurlThreadEnd( void ) {
	if ( rs_curl_handle != NULL ) {
		curl_easy_cleanup( rs_curl_handle );
		rs_curl_handle = NULL;
	}
}


static size_t RS_CurlWrite( char *data, size_t size, size_t nmemb, void *user ) {
	rs_curl_sink_t	*sink = (rs_curl_sink_t *)user;
	size_t			total = size * nmemb;
	char			*grown;

	if ( total == 0 ) {
		return 0;
	}
	if ( total > (size_t)( RS_HTTP_MAX_RESPONSE - sink->size ) ) {
		// stops the transfer (CURLE_WRITE_ERROR): the answer is hostile or broken
		sink->tooLarge = qtrue;
		return 0;
	}
	grown = (char *)realloc( sink->data, (size_t)sink->size + total + 1 );
	if ( grown == NULL ) {
		return 0;
	}
	sink->data = grown;
	memcpy( sink->data + sink->size, data, total );
	sink->size += (int)total;
	sink->data[sink->size] = '\0';
	return total;
}


// the two headers that matter: Retry-After (seconds) and Date
static size_t RS_CurlHeader( char *data, size_t size, size_t nmemb, void *user ) {
	rs_curl_sink_t	*sink = (rs_curl_sink_t *)user;
	size_t			total = size * nmemb;
	char			line[96];

	if ( total >= sizeof( line ) || total < 6 ) {
		return total;
	}
	memcpy( line, data, total );
	line[total] = '\0';
	if ( !Q_stricmpn( line, "Retry-After:", 12 ) ) {
		int seconds = atoi( line + 12 );

		sink->retryAfter = ( seconds > 0 && seconds <= 3600 ) ? seconds : 0;
	} else if ( !Q_stricmpn( line, "Date:", 5 ) ) {
		long long epoch;

		// the same RFC 9110 parser the unit test covers
		char *p = line + 5;

		while ( *p == ' ' ) {
			p++;
		}
		if ( RS_HttpParseDate( p, &epoch ) ) {
			sink->dateEpoch = epoch;
		}
	}
	return total;
}


static CURL *RS_CurlHandle( void ) {
	if ( rs_curl_handle == NULL ) {
		rs_curl_handle = curl_easy_init();
	}
	return rs_curl_handle;
}


qboolean RS_HttpCurlTransport( const rs_http_request_t *req, rs_http_response_t *resp ) {
	CURL				*curl = RS_CurlHandle();
	struct curl_slist	*headers = NULL;
	rs_curl_sink_t		sink;
	char				line[192];
	CURLcode			code;
	long				status = 0;

	memset( &sink, 0, sizeof( sink ) );
	if ( curl == NULL ) {
		Q_strncpyz( resp->error, "curl handle", sizeof( resp->error ) );
		return qfalse;
	}
	// a reused handle keeps its connection, every other option is set again
	curl_easy_reset( curl );

	curl_easy_setopt( curl, CURLOPT_URL, req->url );
	curl_easy_setopt( curl, CURLOPT_NOSIGNAL, 1L );
	curl_easy_setopt( curl, CURLOPT_CONNECTTIMEOUT, (long)RS_HTTP_CONNECT_TIMEOUT_S );
	curl_easy_setopt( curl, CURLOPT_TIMEOUT, (long)RS_HTTP_TOTAL_TIMEOUT_S );
	curl_easy_setopt( curl, CURLOPT_FOLLOWLOCATION, 0L );
	curl_easy_setopt( curl, CURLOPT_SSL_VERIFYPEER, 1L );
	curl_easy_setopt( curl, CURLOPT_SSL_VERIFYHOST, 2L );
	curl_easy_setopt( curl, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2 );
	if ( req->caFile != NULL && req->caFile[0] != '\0' ) {
		curl_easy_setopt( curl, CURLOPT_CAINFO, req->caFile );
	}
	curl_easy_setopt( curl, CURLOPT_USERAGENT, "oDFe-recordsystem" );
	curl_easy_setopt( curl, CURLOPT_WRITEFUNCTION, RS_CurlWrite );
	curl_easy_setopt( curl, CURLOPT_WRITEDATA, &sink );
	curl_easy_setopt( curl, CURLOPT_HEADERFUNCTION, RS_CurlHeader );
	curl_easy_setopt( curl, CURLOPT_HEADERDATA, &sink );
	// proxies from the environment would carry the bearer token through a
	// third party: the API is called directly
	curl_easy_setopt( curl, CURLOPT_PROXY, "" );

	headers = curl_slist_append( headers, "X-Ingame-Api: 1" );
	headers = curl_slist_append( headers, "Accept: application/json" );
	if ( req->body != NULL ) {
		headers = curl_slist_append( headers, "Content-Type: application/json; charset=utf-8" );
	}
	if ( req->bearer != NULL ) {
		Com_sprintf( line, sizeof( line ), "Authorization: Bearer %s", req->bearer );
		headers = curl_slist_append( headers, line );
		RS_SecureZero( line, sizeof( line ) );
	}
	if ( req->keyId != NULL ) {
		Com_sprintf( line, sizeof( line ), "X-Server-Key-Id: %s", req->keyId );
		headers = curl_slist_append( headers, line );
	}
	if ( req->timestamp != NULL ) {
		Com_sprintf( line, sizeof( line ), "X-Timestamp: %s", req->timestamp );
		headers = curl_slist_append( headers, line );
	}
	if ( req->signature != NULL ) {
		Com_sprintf( line, sizeof( line ), "X-Signature: %s", req->signature );
		headers = curl_slist_append( headers, line );
	}
	curl_easy_setopt( curl, CURLOPT_HTTPHEADER, headers );

	if ( !strcmp( req->method, "POST" ) ) {
		curl_easy_setopt( curl, CURLOPT_POST, 1L );
		curl_easy_setopt( curl, CURLOPT_POSTFIELDS, req->body != NULL ? req->body : "" );
		curl_easy_setopt( curl, CURLOPT_POSTFIELDSIZE, (long)req->bodyLen );
	} else {
		curl_easy_setopt( curl, CURLOPT_HTTPGET, 1L );
	}

	code = curl_easy_perform( curl );
	curl_slist_free_all( headers );
	RS_SecureZero( line, sizeof( line ) );

	if ( sink.tooLarge ) {
		curl_easy_getinfo( curl, CURLINFO_RESPONSE_CODE, &status );
		resp->status = status > 0 ? (int)status : 200;
		resp->tooLarge = qtrue;
		free( sink.data );
		return qtrue;
	}
	if ( code != CURLE_OK ) {
		// the library's own text names the failure (timeout, TLS, connect), never a header
		Q_strncpyz( resp->error, curl_easy_strerror( code ), sizeof( resp->error ) );
		free( sink.data );
		return qfalse;
	}
	curl_easy_getinfo( curl, CURLINFO_RESPONSE_CODE, &status );
	resp->status = (int)status;
	resp->body = sink.data;
	resp->bodyLen = sink.size;
	resp->retryAfter = sink.retryAfter;
	resp->dateEpoch = sink.dateEpoch;
	return qtrue;
}

#endif // USE_RECORDSYSTEM && DEDICATED && !RS_HTTP_NO_CURL
