// cl_ss_auth.c - client side of SourceSurge auth: keeps the secret key and signs challenges
#include "common.h"
#include "client.h"
#include "monocypher.h"
#include "ss_auth.h"

// Kept outside the game directory, so no server download or game file can reach it.
static qboolean CL_SSKeyPath( char *out, size_t size )
{
#if XASH_WIN32
	const char *base = getenv( "APPDATA" );
	const char *name = "SourceSurge_identity.key";
#else
	const char *base = getenv( "HOME" );
	const char *name = ".sourcesurge_identity";
#endif
	if( COM_StringEmptyOrNULL( base ))
		return false;
	Q_snprintf( out, size, "%s/%s", base, name );
	return true;
}

// loads the 32 byte seed, creating it on the first launch
static qboolean CL_SSLoadSeed( byte seed[32] )
{
	char path[MAX_SYSPATH];
	char hex[65] = { 0 };
	FILE *f;

	if( !CL_SSKeyPath( path, sizeof( path )))
		return false;

	f = fopen( path, "r" );
	if( f )
	{
		qboolean ok = fscanf( f, "%64s", hex ) == 1 && SS_FromHex( hex, seed, 32 );

		fclose( f );
		if( !ok ) // never overwrite: the player would silently lose his ranking
			Con_Printf( S_ERROR "identity file %s is damaged\n", path );
		return ok;
	}

	if( !SS_Random( seed, 32 ))
		return false;

	f = fopen( path, "w" );
	if( !f )
		return false;
	SS_ToHex( seed, 32, hex );
	fprintf( f, "%s\n", hex );
	fclose( f );
	Con_Printf( "Created your SourceSurge identity: %s (back it up, never share it)\n", path );
	return true;
}

// "ss_auth_challenge <nonce>", stuffed by the server
void CL_SSAuthChallenge_f( void )
{
	byte seed[32], secret[64], pub[32], sig[64];
	byte nonce[SS_NONCE_LEN / 2];
	char pubhex[SS_PUB_LEN + 1], sighex[SS_SIG_LEN + 1];
	char message[256];
	int len;

	if( cls.demoplayback || cls.state < ca_connected || Cmd_Argc() != 2 )
		return;

	if( !SS_FromHex( Cmd_Argv( 1 ), nonce, sizeof( nonce )))
		return;

	if( !CL_SSLoadSeed( seed ))
		return;

	crypto_eddsa_key_pair( secret, pub, seed ); // also wipes the seed
	len = SS_AuthMessage( message, sizeof( message ), NET_AdrToString( cls.serveradr ), Cmd_Argv( 1 ));
	crypto_eddsa_sign( sig, secret, (const byte *)message, len );
	crypto_wipe( secret, sizeof( secret ));

	SS_ToHex( pub, sizeof( pub ), pubhex );
	SS_ToHex( sig, sizeof( sig ), sighex );
	CL_ServerCommand( true, "ss_auth %s %s", pubhex, sighex );
}
