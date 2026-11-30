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
// rs_thread.c -- minimal mutex, condition variable and thread wrapper

#include "rs_thread.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

#if defined( _WIN32 )

static DWORD WINAPI RS_ThreadTrampoline( LPVOID data ) {
	rs_thread_t *t = (rs_thread_t *)data;

	t->func( t->arg );
	return 0;
}

void RS_MutexInit( rs_mutex_t *m ) {
	InitializeSRWLock( &m->handle );
}

void RS_MutexDestroy( rs_mutex_t *m ) {
	(void)m;	// SRW locks have no destructor
}

void RS_MutexLock( rs_mutex_t *m ) {
	AcquireSRWLockExclusive( &m->handle );
}

void RS_MutexUnlock( rs_mutex_t *m ) {
	ReleaseSRWLockExclusive( &m->handle );
}

void RS_CondInit( rs_cond_t *c ) {
	InitializeConditionVariable( &c->handle );
}

void RS_CondDestroy( rs_cond_t *c ) {
	(void)c;	// condition variables have no destructor
}

void RS_CondWait( rs_cond_t *c, rs_mutex_t *m ) {
	SleepConditionVariableSRW( &c->handle, &m->handle, INFINITE, 0 );
}

void RS_CondSignal( rs_cond_t *c ) {
	WakeConditionVariable( &c->handle );
}

void RS_CondBroadcast( rs_cond_t *c ) {
	WakeAllConditionVariable( &c->handle );
}

qboolean RS_ThreadCreate( rs_thread_t *t, void *( *func )( void * ), void *arg ) {
	t->func = func;
	t->arg = arg;
	t->handle = CreateThread( NULL, 0, RS_ThreadTrampoline, t, 0, NULL );
	return t->handle != NULL;
}

void RS_ThreadJoin( rs_thread_t *t ) {
	if ( t->handle != NULL ) {
		WaitForSingleObject( t->handle, INFINITE );
		CloseHandle( t->handle );
		t->handle = NULL;
	}
}

#else

static void *RS_ThreadTrampoline( void *data ) {
	rs_thread_t *t = (rs_thread_t *)data;

	t->func( t->arg );
	return NULL;
}

void RS_MutexInit( rs_mutex_t *m ) {
	pthread_mutex_init( &m->handle, NULL );
}

void RS_MutexDestroy( rs_mutex_t *m ) {
	pthread_mutex_destroy( &m->handle );
}

void RS_MutexLock( rs_mutex_t *m ) {
	pthread_mutex_lock( &m->handle );
}

void RS_MutexUnlock( rs_mutex_t *m ) {
	pthread_mutex_unlock( &m->handle );
}

void RS_CondInit( rs_cond_t *c ) {
	pthread_cond_init( &c->handle, NULL );
}

void RS_CondDestroy( rs_cond_t *c ) {
	pthread_cond_destroy( &c->handle );
}

void RS_CondWait( rs_cond_t *c, rs_mutex_t *m ) {
	pthread_cond_wait( &c->handle, &m->handle );
}

void RS_CondSignal( rs_cond_t *c ) {
	pthread_cond_signal( &c->handle );
}

void RS_CondBroadcast( rs_cond_t *c ) {
	pthread_cond_broadcast( &c->handle );
}

qboolean RS_ThreadCreate( rs_thread_t *t, void *( *func )( void * ), void *arg ) {
	t->func = func;
	t->arg = arg;
	return pthread_create( &t->handle, NULL, RS_ThreadTrampoline, t ) == 0;
}

void RS_ThreadJoin( rs_thread_t *t ) {
	pthread_join( t->handle, NULL );
}

#endif // _WIN32

#endif // USE_RECORDSYSTEM && DEDICATED
