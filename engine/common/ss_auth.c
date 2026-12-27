// ss_auth.c - helpers shared by the client and server side of SourceSurge auth
#include "common.h"
#include "ss_auth.h"

#if XASH_WIN32
#include <windows.h>
BOOLEAN WINAPI SystemFunction036( PVOID buffer, ULONG length ); // RtlGenRandom, advapi32
#endif

qboolean SS_Random( byte *out, size_t size )
{
#if XASH_WIN32
	return SystemFunction036( out, (ULONG)size ) ? true : false;
#else
	FILE *f = fopen( "/dev/urandom", "rb" );
	size_t n;

	if( !f )
		return false;
	n = fread( out, 1, size, f );
	fclose( f );
	return n == size;
#endif
}

void SS_ToHex( const byte *in, size_t size, char *out )
{
	static const char digits[] = "0123456789abcdef";

	for( size_t i = 0; i < size; i++ )
	{
		out[i * 2] = digits[in[i] >> 4];
		out[i * 2 + 1] = digits[in[i] & 15];
	}
	out[size * 2] = 0;
}

static int SS_HexValue( char c )
{
	if( c >= '0' && c <= '9' ) return c - '0';
	if( c >= 'a' && c <= 'f' ) return c - 'a' + 10;
	return -1;
}

qboolean SS_FromHex( const char *in, byte *out, size_t size )
{
	if( Q_strlen( in ) != size * 2 )
		return false;

	for( size_t i = 0; i < size; i++ )
	{
		int hi = SS_HexValue( in[i * 2] ), lo = SS_HexValue( in[i * 2 + 1] );

		if( hi < 0 || lo < 0 )
			return false;
		out[i] = (byte)(( hi << 4 ) | lo );
	}
	return true;
}

// what gets signed: tied to the server address so a signature cannot be replayed elsewhere
int SS_AuthMessage( char *out, size_t size, const char *address, const char *nonce )
{
	return Q_snprintf( out, size, "SSAUTH1|%s|%s", address, nonce );
}
