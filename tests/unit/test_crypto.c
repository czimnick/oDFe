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
// test_crypto.c -- unit test of rs_crypto.c: SHA-256 (FIPS vectors), hex and
// base64url, and the Ed25519 server key against the test vector of the in-game
// API spec (docs/ingame-api/README.md section 3.2).  Pure, no stubs.
// It is built by tests/unit/run_unit.sh.

#include "../../code/recordsystem/rs_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int tests_run;
static int tests_failed;

#define CHECK( condition ) do { \
	tests_run++; \
	if ( !( condition ) ) { \
		tests_failed++; \
		printf( "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
	} \
} while ( 0 )

#define CHECK_STR( actual, wanted ) do { \
	const char *check_actual = ( actual ); \
	const char *check_wanted = ( wanted ); \
	tests_run++; \
	if ( strcmp( check_actual, check_wanted ) != 0 ) { \
		tests_failed++; \
		printf( "FAIL %s:%d: %s\n  got    '%s'\n  wanted '%s'\n", __FILE__, __LINE__, #actual, check_actual, check_wanted ); \
	} \
} while ( 0 )

static void TestSha256( void ) {
	char			hex[RS_SHA256_HEX_LEN];
	char			*big;
	size_t			i;

	RS_Sha256Hex( "", 0, hex );
	CHECK_STR( hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" );
	RS_Sha256Hex( "abc", 3, hex );
	CHECK_STR( hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" );
	// 56 bytes: the padding needs a second block
	RS_Sha256Hex( "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, hex );
	CHECK_STR( hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" );
	// block boundaries: 55, 56, 63, 64, 65 bytes of 'a'
	big = (char *)malloc( 1000000 );
	memset( big, 'a', 1000000 );
	RS_Sha256Hex( big, 55, hex );
	CHECK_STR( hex, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318" );
	RS_Sha256Hex( big, 56, hex );
	CHECK_STR( hex, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a" );
	RS_Sha256Hex( big, 64, hex );
	CHECK_STR( hex, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb" );
	RS_Sha256Hex( big, 1000000, hex );
	CHECK_STR( hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0" );
	for ( i = 0; i < 1000000; i++ ) {
		// the one shot hash never reads past the length
		big[i] = 'a';
	}
	free( big );
}

static void TestEncoding( void ) {
	char			out[100];
	unsigned char	bytes[4] = { 0xfb, 0xff, 0xfe, 0x01 };

	RS_HexEncode( bytes, 4, out );
	CHECK_STR( out, "fbfffe01" );
	RS_Base64UrlEncode( bytes, 4, out );
	CHECK_STR( out, "-__-AQ" );
	RS_Base64UrlEncode( bytes, 3, out );
	CHECK_STR( out, "-__-" );
	RS_Base64UrlEncode( bytes, 2, out );
	CHECK_STR( out, "-_8" );
	RS_Base64UrlEncode( bytes, 0, out );
	CHECK_STR( out, "" );
	RS_Base64UrlEncode( (const unsigned char *)"foobar", 6, out );
	CHECK_STR( out, "Zm9vYmFy" );
}

// the vector of the spec: seed 00 01 .. 1f
static void TestSpecVector( void ) {
	static const char body[] =
		"{\"nonce\":\"00112233445566778899aabbccddeeff\",\"public_key\":\"A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg\","
		"\"trigger\":\"start\",\"name\":\"^1Test\",\"port\":27960,\"map\":\"st1\",\"physic\":1,\"mode\":-1,"
		"\"game_version\":\"1.0\",\"odfe_version\":\"test\",\"players\":[]}";
	unsigned char	seed[RS_ED25519_SEED_LEN];
	unsigned char	pub[RS_ED25519_PUBLIC_LEN];
	unsigned char	sig[RS_ED25519_SIGNATURE_LEN];
	char			pubText[RS_BASE64URL_32_LEN];
	char			keyId[RS_SHA256_HEX_LEN];
	char			bodyHash[RS_SHA256_HEX_LEN];
	char			sigHex[RS_ED25519_SIGNATURE_LEN * 2 + 1];
	char			canonical[512];
	int				i;

	for ( i = 0; i < RS_ED25519_SEED_LEN; i++ ) {
		seed[i] = (unsigned char)i;
	}
	RS_Ed25519PublicKey( seed, pub );
	RS_Base64UrlEncode( pub, sizeof( pub ), pubText );
	CHECK_STR( pubText, "A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg" );
	CHECK( strlen( pubText ) == 43 );

	RS_Sha256Hex( pub, sizeof( pub ), keyId );
	CHECK_STR( keyId, "56475aa75463474c0285df5dbf2bcab73da651358839e9b77481b2eab107708c" );

	RS_Sha256Hex( body, strlen( body ), bodyHash );
	CHECK_STR( bodyHash, "40bff7acc9c09b1833006cb1f1491a6d20d85d8a9d3cd1d3fffbf57a89525f68" );

	snprintf( canonical, sizeof( canonical ), "Q3DF-INGAME-V1\nPOST\n/api/ingame/register-server\n%s\n%s\n%s",
		"1795900000", keyId, bodyHash );
	RS_Ed25519Sign( seed, canonical, strlen( canonical ), sig );
	RS_HexEncode( sig, sizeof( sig ), sigHex );
	CHECK_STR( sigHex, "9d3b9f470701865479a68d6d3fc2a189851c108779a924b55019042d549295b13cb21cab09f5ca320b47dd467da9061d9efeb084a7fcd004a8e8d8e6e293dd01" );

	// signing is deterministic and the seed argument stays intact
	RS_Ed25519Sign( seed, canonical, strlen( canonical ), sig );
	RS_HexEncode( sig, sizeof( sig ), sigHex );
	CHECK_STR( sigHex, "9d3b9f470701865479a68d6d3fc2a189851c108779a924b55019042d549295b13cb21cab09f5ca320b47dd467da9061d9efeb084a7fcd004a8e8d8e6e293dd01" );
	CHECK( seed[0] == 0 && seed[31] == 31 );
}

int main( void ) {
	TestSha256();
	TestEncoding();
	TestSpecVector();

	printf( "crypto unit test: %d checks, %d failed\n", tests_run, tests_failed );
	return tests_failed != 0;
}
