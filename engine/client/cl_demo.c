/*
cl_demo.c - demo record & playback
Copyright (C) 2007 Uncle Mike

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include "common.h"
#include "client.h"
#include "net_encode.h"
#include "platform/platform.h"

#define dem_unknown		0	// unknown command
#define dem_norewind	1	// startup message
#define dem_read		2	// it's a normal network packet
#define dem_jumptime	3	// move the demostart time value forward by this amount
#define dem_userdata	4	// userdata from the client.dll
#define dem_usercmd		5	// read usercmd_t
#define dem_stop		6	// end of time
#define dem_lastcmd		dem_stop

#define DEMO_STARTUP	0	// this lump contains startup info needed to spawn into the server
#define DEMO_NORMAL		1	// this lump contains playback info of messages, etc., needed during playback.

// Demo flags
#define FDEMO_TITLE		0x01	// Show title
#define FDEMO_PLAY		0x04	// Playing cd track
#define FDEMO_FADE_IN_SLOW	0x08	// Fade in (slow)
#define FDEMO_FADE_IN_FAST	0x10	// Fade in (fast)
#define FDEMO_FADE_OUT_SLOW	0x20	// Fade out (slow)
#define FDEMO_FADE_OUT_FAST	0x40	// Fade out (fast)

#define IDEMOHEADER		(('M'<<24)+('E'<<16)+('D'<<8)+'I') // little-endian "IDEM"
#define DEMO_PROTOCOL	3

#define PROTOCOL_GOLDSRC_VERSION_DEMO (PROTOCOL_GOLDSRC_VERSION | (BIT( 7 ))) // should be 48, only to differentiate it from PROTOCOL_LEGACY_VERSION

const char *demo_cmd[dem_lastcmd+1] =
{
	"dem_unknown",
	"dem_norewind",
	"dem_read",
	"dem_jumptime",
	"dem_userdata",
	"dem_usercmd",
	"dem_stop",
};

#pragma pack( push, 1 )
typedef struct
{
	int		id;		// should be IDEM
	int		dem_protocol;	// should be DEMO_PROTOCOL
	int		net_protocol;	// should be PROTOCOL_VERSION
	double		host_fps;		// fps for demo playing
	char		mapname[64];	// name of map
	char		comment[64];	// comment for demo
	char		gamedir[64];	// name of game directory (FS_Gamedir())
	int		directory_offset;	// offset of Entry Directory.
} demoheader_t;
#pragma pack( pop )

typedef struct
{
	int		entrytype;	// DEMO_STARTUP or DEMO_NORMAL
	float		playback_time;	// time of track
	int		playback_frames;	// # of frames in track
	int		offset;		// file offset of track data
	int		length;		// length of track
	int		flags;		// FX-flags
	char		description[64];	// entry description
} demoentry_t;

typedef struct
{
	demoentry_t	*entries;		// track entry info
	int32_t		numentries;	// number of tracks
} demodirectory_t;

// add angles
typedef struct
{
	float		starttime;
	vec3_t		viewangles;
} demoangle_t;

// private demo states
struct
{
	demoheader_t	header;
	demoentry_t	*entry;
	demodirectory_t	directory;
	int		framecount;
	float		starttime;
	float		realstarttime;
	float		timestamp;
	float		lasttime;
	int		entryIndex;

	// interpolation stuff
	demoangle_t	cmds[ANGLE_BACKUP];
	int		angle_position;
} demo;

static qboolean CL_NextDemo( void );
static qboolean CL_DemoIsHeld( void );
static qboolean dt_keepconsole;	// a seek restart is in flight: keep the console open

static int CL_GetDemoNetProtocol( connprotocol_t proto )
{
	switch( proto )
	{
	case PROTO_CURRENT:
		return PROTOCOL_VERSION;
	case PROTO_QUAKE:
		return PROTOCOL_VERSION_QUAKE;
	case PROTO_GOLDSRC:
		return PROTOCOL_GOLDSRC_VERSION_DEMO;
	}

	return PROTOCOL_VERSION;
}

static connprotocol_t CL_GetProtocolFromDemo( int net_protocol )
{
	switch( net_protocol )
	{
	case PROTOCOL_VERSION:
		return PROTO_CURRENT;
	case PROTOCOL_VERSION_QUAKE:
		return PROTO_QUAKE;
	case PROTOCOL_GOLDSRC_VERSION_DEMO:
		return PROTO_GOLDSRC;
	}

	return PROTO_CURRENT;
}

/*
====================
CL_StartupDemoHeader

spooling demo header in case
we record a demo on this level
====================
*/
void CL_StartupDemoHeader( void )
{
	CL_CloseDemoHeader();

	cls.demoheader = FS_Open( "demoheader.tmp", "w+bm", true );

	if( !cls.demoheader )
	{
		Con_DPrintf( S_ERROR "couldn't open temporary header file.\n" );
		return;
	}

	Con_Printf( "Spooling demo header.\n" );
}

/*
====================
CL_CloseDemoHeader

close demoheader file on engine shutdown
====================
*/
void CL_CloseDemoHeader( void )
{
	if( !cls.demoheader )
		return;

	FS_Close( cls.demoheader );
}

/*
====================
CL_GetDemoRecordClock

write time while demo is recording
====================
*/
static float CL_GetDemoRecordClock( void )
{
	return cl.mtime[0];
}

/*
====================
CL_GetDemoPlaybackClock

overwrite host.realtime
====================
*/
static float CL_GetDemoPlaybackClock( void )
{
	return host.realtime + host.frametime;
}

/*
====================
CL_GetDemoFramerate

overwrite host.frametime
====================
*/
double CL_GetDemoFramerate( void )
{
	if( cls.timedemo )
		return 0.0;
	return bound( MIN_FPS, demo.header.host_fps, MAX_FPS_HARD );
}

/*
=================
CL_DemoAborted
=================
*/
static void CL_DemoAborted( void )
{
	if( cls.demofile )
		FS_Close( cls.demofile );
	cls.demoplayback = false;
	cls.changedemo = false;
	cls.timedemo = false;
	demo.framecount = 0;
	cls.demofile = NULL;
	cls.demonum = -1;

	Cvar_DirectSet( &v_dark, "0" );
}

/*
====================
CL_WriteDemoCmdHeader

Writes the demo command header and time-delta
====================
*/
static void CL_WriteDemoCmdHeader( byte cmd, file_t *file )
{
	Assert( cmd >= 1 && cmd <= dem_lastcmd );
	if( !file ) return;

	// command
	FS_Write( file, &cmd, sizeof( byte ));

	// time offset
	float dt = (float)(CL_GetDemoRecordClock() - demo.starttime);
	FS_Write( file, &dt, sizeof( float ));
}

/*
====================
CL_WriteDemoJumpTime

Update level time on a next level
====================
*/
void CL_WriteDemoJumpTime( void )
{
	if( cls.demowaiting || !cls.demofile )
		return;

	demo.starttime = CL_GetDemoRecordClock(); // setup the demo starttime

	// demo playback should read this as an incoming message.
	// write the client's realtime value out so we can synchronize the reads.
	CL_WriteDemoCmdHeader( dem_jumptime, cls.demofile );
}

/*
====================
CL_WriteDemoUserCmd

Writes the current user cmd
====================
*/
void CL_WriteDemoUserCmd( int cmdnumber )
{
	sizebuf_t	buf;
	word	bytes;
	byte	data[1024];

	if( !cls.demorecording || !cls.demofile )
		return;

	CL_WriteDemoCmdHeader( dem_usercmd, cls.demofile );

	FS_Write( cls.demofile, &cls.netchan.outgoing_sequence, sizeof( int ));
	FS_Write( cls.demofile, &cmdnumber, sizeof( int ));

	// write usercmd_t
	MSG_Init( &buf, "UserCmd", data, sizeof( data ));
	CL_WriteUsercmd( PROTO_CURRENT, &buf, -1, cmdnumber ); // always no delta, always in current protocol

	bytes = MSG_GetNumBytesWritten( &buf );

	FS_Write( cls.demofile, &bytes, sizeof( word ));
	FS_Write( cls.demofile, data, bytes );
}

/*
====================
CL_WriteDemoSequence

Save state of cls.netchan sequences
so that we can play the demo correctly.
====================
*/
static void CL_WriteDemoSequence( file_t *file )
{
	Assert( file != NULL );

	FS_Write( file, &cls.netchan.incoming_sequence, sizeof( int ));
	FS_Write( file, &cls.netchan.incoming_acknowledged, sizeof( int ));
	FS_Write( file, &cls.netchan.incoming_reliable_acknowledged, sizeof( int ));
	FS_Write( file, &cls.netchan.incoming_reliable_sequence, sizeof( int ));
	FS_Write( file, &cls.netchan.outgoing_sequence, sizeof( int ));
	FS_Write( file, &cls.netchan.reliable_sequence, sizeof( int ));
	FS_Write( file, &cls.netchan.last_reliable_sequence, sizeof( int ));
}

/*
====================
CL_WriteDemoMessage

Dumps the current net message, prefixed by the length
====================
*/
void CL_WriteDemoMessage( qboolean startup, int start, sizebuf_t *msg )
{
	file_t	*file = startup ? cls.demoheader : cls.demofile;
	int	swlen;
	byte	c;

	if( !file ) return;

	swlen = MSG_GetNumBytesWritten( msg ) - start;
	if( swlen <= 0 ) return;

	if( !startup ) demo.framecount++;

	// demo playback should read this as an incoming message.
	c = (cls.state != ca_active) ? dem_norewind : dem_read;

	CL_WriteDemoCmdHeader( c, file );
	CL_WriteDemoSequence( file );

	// write the length out.
	FS_Write( file, &swlen, sizeof( int ));

	// output the buffer. Skip the network packet stuff.
	FS_Write( file, MSG_GetData( msg ) + start, swlen );
}

/*
====================
CL_WriteDemoUserMessage

Dumps the user message (demoaction)
====================
*/
void GAME_EXPORT CL_WriteDemoUserMessage( int size, byte *buffer )
{
	if( !cls.demorecording || cls.demowaiting )
		return;

	if( !cls.demofile || !buffer || size <= 0 )
		return;

	CL_WriteDemoCmdHeader( dem_userdata, cls.demofile );

	// write the length out.
	FS_Write( cls.demofile, &size, sizeof( int ));

	// output the buffer.
	FS_Write( cls.demofile, buffer, size );
}

/*
====================
CL_WriteDemoHeader

Write demo header
====================
*/
static void CL_WriteDemoHeader( const char *name )
{
	Con_Printf( "recording to %s.\n", name );
	cls.demofile = FS_Open( name, "wb", false );
	cls.demotime = 0.0;

	if( !cls.demofile )
	{
		Con_Printf( S_ERROR "couldn't open %s.\n", name );
		return;
	}

	cls.demorecording = true;
	cls.demowaiting = true;	// don't start saving messages until a non-delta compressed message is received

	double maxfps = fps_override.value ? MAX_FPS_HARD : MAX_FPS_SOFT;

	memset( &demo.header, 0, sizeof( demo.header ));

	demo.header.id = IDEMOHEADER;
	demo.header.dem_protocol = DEMO_PROTOCOL;
	demo.header.net_protocol = CL_GetDemoNetProtocol( cls.net_protocol );
	demo.header.host_fps = host_maxfps.value ? bound( MIN_FPS, host_maxfps.value, maxfps ) : maxfps;
	Q_strncpy( demo.header.mapname, clgame.mapname, sizeof( demo.header.mapname ));
	Q_strncpy( demo.header.comment, clgame.maptitle, sizeof( demo.header.comment ));
	Q_strncpy( demo.header.gamedir, FS_Gamedir(), sizeof( demo.header.gamedir ));

	// write header
	FS_Write( cls.demofile, &demo.header, sizeof( demo.header ));

	demo.directory.numentries = 2;
	demo.directory.entries = Mem_Calloc( cls.mempool, sizeof( demoentry_t ) * demo.directory.numentries );

	// DIRECTORY ENTRY # 0
	demo.entry = &demo.directory.entries[0];	// only one here.
	demo.entry->entrytype = DEMO_STARTUP;
	demo.entry->playback_time = 0.0f;		// startup takes 0 time.
	demo.entry->offset = FS_Tell( cls.demofile );	// position for this chunk.

	// finish off the startup info.
	CL_WriteDemoCmdHeader( dem_stop, cls.demoheader );
	FS_Flush( cls.demoheader );

	// now copy the stuff we cached from the server.
	int copysize, savepos;
	copysize = savepos = FS_Tell( cls.demoheader );

	FS_Seek( cls.demoheader, 0, SEEK_SET );

	FS_FileCopy( cls.demofile, cls.demoheader, copysize );

	// jump back to end, in case we record another demo for this session.
	FS_Seek( cls.demoheader, savepos, SEEK_SET );

	demo.starttime = CL_GetDemoRecordClock();	// setup the demo starttime
	demo.realstarttime = demo.starttime;
	demo.framecount = 0;
	cls.td_startframe = host.framecount;
	cls.td_lastframe = -1;			// get a new message this frame

	// now move on to entry # 1, the first data chunk.
	int curpos = FS_Tell( cls.demofile );
	demo.entry->length = curpos - demo.entry->offset;

	// now we are writing the first real lump.
	demo.entry = &demo.directory.entries[1]; // first real data lump
	demo.entry->entrytype = DEMO_NORMAL;
	demo.entry->playback_time = 0.0f; // startup takes 0 time.

	demo.entry->offset = FS_Tell( cls.demofile );

	// demo playback should read this as an incoming message.
	// write the client's realtime value out so we can synchronize the reads.
	CL_WriteDemoCmdHeader( dem_jumptime, cls.demofile );

	if( clgame.hInstance ) clgame.dllFuncs.pfnReset();

	Cbuf_InsertText( "fullupdate\n" );
	Cbuf_Execute();
}

/*
=================
CL_StopRecord

finish recording demo
=================
*/
static void CL_StopRecord( void )
{
	if( !cls.demorecording ) return;

	// demo playback should read this as an incoming message.
	CL_WriteDemoCmdHeader( dem_stop, cls.demofile );

	float stoptime = CL_GetDemoRecordClock();
	if( clgame.hInstance ) clgame.dllFuncs.pfnReset();

	int curpos = FS_Tell( cls.demofile );
	demo.entry->length = curpos - demo.entry->offset;
	demo.entry->playback_time = stoptime - demo.realstarttime;
	demo.entry->playback_frames = demo.framecount;

	//  Now write out the directory and free it and touch up the demo header.
	FS_Write( cls.demofile, &demo.directory.numentries, sizeof( int ));

	for( int i = 0; i < demo.directory.numentries; i++ )
		FS_Write( cls.demofile, &demo.directory.entries[i], sizeof( demoentry_t ));

	Mem_Free( demo.directory.entries );
	demo.directory.numentries = 0;

	demo.header.directory_offset = curpos;
	FS_Seek( cls.demofile, 0, SEEK_SET );
	FS_Write( cls.demofile, &demo.header, sizeof( demo.header ));

	FS_Close( cls.demofile );
	cls.demofile = NULL;
	cls.demorecording = false;
	cls.demoname[0] = '\0';
	cls.td_lastframe = host.framecount;
	gameui.globals->demoname[0] = '\0';
	demo.header.host_fps = 0.0;

	int frames = cls.td_lastframe - cls.td_startframe;
	Con_Printf( "Completed demo\nRecording time: %02d:%02d, frames %i\n", (int)(cls.demotime / 60.0f), (int)fmod(cls.demotime, 60.0f), frames );
	cls.demotime = 0.0;
}

/*
=================
CL_DrawDemoRecording
=================
*/
void CL_DrawDemoRecording( void )
{
	char	string[64];
	rgba_t	color = { 255, 255, 255, 255 };
	int	len;

	if(!( host_developer.value && cls.demorecording ))
		return;

	int pos = FS_Tell( cls.demofile );
	Q_snprintf( string, sizeof( string ), "^1RECORDING:^7 %s: %s time: %02d:%02d", cls.demoname,
		Q_memprint( pos ), (int)(cls.demotime / 60.0f ), (int)fmod( cls.demotime, 60.0f ));

	Con_DrawStringLen( string, &len, NULL );
	Con_DrawString(( refState.width - len ) >> 1, refState.height >> 4, string, color );
}

/*
=======================================================================

CLIENT SIDE DEMO PLAYBACK

=======================================================================
*/
/*
=================
CL_ReadDemoCmdHeader

read the demo command
=================
*/
static qboolean CL_ReadDemoCmdHeader( byte *cmd, float *dt )
{
	// read the command
	// HACKHACK: skip NOPs
	do
	{
		FS_Read( cls.demofile, cmd, sizeof( byte ));
	} while( *cmd == dem_unknown );

	if( *cmd > dem_lastcmd )
	{
		Con_Printf( S_ERROR "Demo cmd %d > %d, file offset = %d\n", *cmd, dem_lastcmd, (int)FS_Tell( cls.demofile ));
		CL_DemoCompleted();
		return false;
	}

	// read the timestamp
	FS_Read( cls.demofile, dt, sizeof( float ));

	return true;
}

/*
=================
CL_ReadDemoUserCmd

read the demo usercmd for predicting
and smooth movement during playback the demo
=================
*/
static void CL_ReadDemoUserCmd( qboolean discard )
{
	byte	data[1024];
	int	cmdnumber;
	int	outgoing_sequence;
	runcmd_t	*pcmd;
	word	bytes;

	FS_Read( cls.demofile, &outgoing_sequence, sizeof( int ));
	FS_Read( cls.demofile, &cmdnumber, sizeof( int ));
	FS_Read( cls.demofile, &bytes, sizeof( short ));

	if( bytes >= sizeof( data ))
	{
		Con_Printf( S_ERROR "%s: too large dem_usercmd (size %u seq %i)\n", __func__, bytes, outgoing_sequence );
		CL_DemoAborted();
		return;
	}

	FS_Read( cls.demofile, data, bytes );

	if( !discard )
	{
		const usercmd_t nullcmd = { 0 };
		sizebuf_t		buf;
		demoangle_t	*a;

		MSG_Init( &buf, "UserCmd", data, sizeof( data ));

		// a1ba: I have no proper explanation why
		cmdnumber++;

		pcmd = &cl.commands[cmdnumber & CL_UPDATE_MASK];
		pcmd->processedfuncs = false;
		pcmd->senttime = 0.0f;
		pcmd->receivedtime = 0.1f;
		pcmd->frame_lerp = 0.1f;
		pcmd->heldback = false;
		pcmd->sendsize = 1;

		// always delta'ing from null
		MSG_ReadDeltaUsercmd( &buf, &nullcmd, &pcmd->cmd );

		// make sure what interp info contain angles from different frames
		// or lerping will stop working
		if( demo.lasttime != demo.timestamp )
		{
			// select entry into circular buffer
			demo.angle_position = (demo.angle_position + 1) & ANGLE_MASK;
			a = &demo.cmds[demo.angle_position];

			// record update
			a->starttime = demo.timestamp;
			VectorCopy( pcmd->cmd.viewangles, a->viewangles );
			demo.lasttime = demo.timestamp;
		}

		// NOTE: we need to have the current outgoing sequence correct
		// so we can do prediction correctly during playback
		cls.netchan.outgoing_sequence = outgoing_sequence;

		// save last usercmd
		cl.cmd = pcmd->cmd;
	}
}

/*
=================
CL_ReadDemoSequence

read netchan sequences
=================
*/
static void CL_ReadDemoSequence( qboolean discard )
{
	int	incoming_sequence;
	int	incoming_acknowledged;
	int	incoming_reliable_acknowledged;
	int	incoming_reliable_sequence;
	int	outgoing_sequence;
	int	reliable_sequence;
	int	last_reliable_sequence;

	FS_Read( cls.demofile, &incoming_sequence, sizeof( int ));
	FS_Read( cls.demofile, &incoming_acknowledged, sizeof( int ));
	FS_Read( cls.demofile, &incoming_reliable_acknowledged, sizeof( int ));
	FS_Read( cls.demofile, &incoming_reliable_sequence, sizeof( int ));
	FS_Read( cls.demofile, &outgoing_sequence, sizeof( int ));
	FS_Read( cls.demofile, &reliable_sequence, sizeof( int ));
	FS_Read( cls.demofile, &last_reliable_sequence, sizeof( int ));

	if( discard ) return;

	cls.netchan.incoming_sequence	= incoming_sequence;
	cls.netchan.incoming_acknowledged = incoming_acknowledged;
	cls.netchan.incoming_reliable_acknowledged = incoming_reliable_acknowledged;
	cls.netchan.incoming_reliable_sequence = incoming_reliable_sequence;
	cls.netchan.outgoing_sequence	= outgoing_sequence;
	cls.netchan.reliable_sequence	= reliable_sequence;
	cls.netchan.last_reliable_sequence = last_reliable_sequence;
}

/*
=================
CL_DemoStartPlayback
=================
*/
static void CL_DemoStartPlayback( int mode )
{
	if( cls.changedemo )
	{
		int maxclients = cl.maxclients;

		S_StopAllSounds( true );
		SCR_BeginLoadingPlaque( false );

		CL_ClearState( );
		CL_InitEdicts( maxclients ); // re-arrange edicts
	}
	else
	{
		// NOTE: at this point demo is still valid
		CL_Disconnect();
		SV_Shutdown( "Server was killed due to demo playback start\n" );

		if( !dt_keepconsole )
			Con_FastClose();

		UI_SetActiveMenu( false );

		if( dt_keepconsole )
			Key_SetKeyDest( key_console );
	}

	cls.demoplayback = mode;
	cls.state = ca_connected;
	cl.background = (cls.demonum != -1) ? true : false;
	cls.spectator = false;
	cls.signon = 0;

	demo.starttime = CL_GetDemoPlaybackClock(); // for determining whether to read another message

	CL_SetupNetchanForProtocol( cls.net_protocol );

	memset( demo.cmds, 0, sizeof( demo.cmds ));
	demo.angle_position = 1;
	demo.framecount = 0;
	cls.lastoutgoingcommand = -1;
 	cls.nextcmdtime = host.realtime;
	cl.last_command_ack = -1;
}

/*
=================
CL_DemoCompleted
=================
*/
void CL_DemoCompleted( void )
{
	if( cls.demonum != -1 )
		cls.changedemo = true;

	CL_StopPlayback();

	if( !CL_NextDemo() && !cls.changedemo )
		UI_SetActiveMenu( true );

	Cvar_DirectSet( &v_dark, "0" );
}

/*
=================
CL_DemoMoveToNextSection

returns true on success, false on failure
g-cont. probably captain obvious mode is ON
=================
*/
static qboolean CL_DemoMoveToNextSection( void )
{
	if( ++demo.entryIndex >= demo.directory.numentries )
	{
		// done
		CL_DemoCompleted();
		return false;
	}

	// switch to next section, we got a dem_stop
	demo.entry = &demo.directory.entries[demo.entryIndex];

	// ready to continue reading, reset clock.
	FS_Seek( cls.demofile, demo.entry->offset, SEEK_SET );

	// time is now relative to this chunk's clock.
	demo.starttime = CL_GetDemoPlaybackClock();
	demo.framecount = 0;

	return true;
}

static qboolean CL_ReadRawNetworkData( byte *buffer, size_t *length )
{
	int	msglen = 0;

	Assert( buffer != NULL );
	Assert( length != NULL );

	*length = 0; // assume we fail
	FS_Read( cls.demofile, &msglen, sizeof( int ));

	if( msglen < 0 )
	{
		Con_Reportf( S_ERROR "Demo message length < 0\n" );
		CL_DemoCompleted();
		return false;
	}

	if( msglen > MAX_INIT_MSG )
	{
		Con_Reportf( S_ERROR "Demo message %i > %i\n", msglen, MAX_INIT_MSG );
		CL_DemoCompleted();
		return false;
	}

	if( msglen > 0 )
	{
		if( FS_Read( cls.demofile, buffer, msglen ) != msglen )
		{
			Con_Reportf( S_ERROR "Error reading demo message data\n" );
			CL_DemoCompleted();
			return false;
		}
	}

	cls.netchan.last_received = host.realtime;
	cls.netchan.total_received += msglen;
	*length = msglen;

	if( cls.state != ca_active )
		Cbuf_Execute();

	return true;
}

/*
=================
CL_DemoReadMessageQuake

reads demo data and write it to client
=================
*/
static qboolean CL_DemoReadMessageQuake( byte *buffer, size_t *length )
{
	vec3_t		viewangles;
	int		msglen = 0;

	*length = 0; // assume we fail

	// decide if it is time to grab the next message
	if( cls.signon == SIGNONS )	// allways grab until fully connected
	{
		if( cls.timedemo )
		{
			if( host.framecount == cls.td_lastframe )
				return false; // already read this frame's message

			cls.td_lastframe = host.framecount;

			// if this is the second frame, grab the real td_starttime
			// so the bogus time on the first frame doesn't count
			if( host.framecount == cls.td_startframe + 1 )
				cls.td_starttime = host.realtime;
		}
		else if( cl.time <= cl.mtime[0] )
		{
			// don't need another message yet
			return false;
		}
	}

	// get the next message
	FS_Read( cls.demofile, &msglen, sizeof( int ));
	FS_Read( cls.demofile, &viewangles[0], sizeof( float ));
	FS_Read( cls.demofile, &viewangles[1], sizeof( float ));
	FS_Read( cls.demofile, &viewangles[2], sizeof( float ));
	cls.netchan.incoming_sequence++;
	demo.timestamp = cl.mtime[0];
	cl.skip_interp = false;

	// make sure what interp info contain angles from different frames
	// or lerping will stop working
	if( demo.lasttime != demo.timestamp )
	{
		// select entry into circular buffer
		demo.angle_position = (demo.angle_position + 1) & ANGLE_MASK;
		demoangle_t *a = &demo.cmds[demo.angle_position];

		// record update
		a->starttime = demo.timestamp;
		VectorCopy( viewangles, a->viewangles );
		demo.lasttime = demo.timestamp;
	}

	if( msglen < 0 )
	{
		Con_Reportf( S_ERROR "Demo message length < 0\n" );
		CL_DemoCompleted();
		return false;
	}

	if( msglen > MAX_INIT_MSG )
	{
		Con_Reportf( S_ERROR "Demo message %i > %i\n", msglen, MAX_INIT_MSG );
		CL_DemoCompleted();
		return false;
	}

	if( msglen > 0 )
	{
		if( FS_Read( cls.demofile, buffer, msglen ) != msglen )
		{
			Con_Reportf( S_ERROR "Error reading demo message data\n" );
			CL_DemoCompleted();
			return false;
		}
	}

	cls.netchan.last_received = host.realtime;
	cls.netchan.total_received += msglen;
	*length = msglen;

	if( cls.state != ca_active )
		Cbuf_Execute();
	return true;
}

/*
=================
CL_DemoReadMessage

reads demo data and write it to client
=================
*/
qboolean CL_DemoReadMessage( byte *buffer, size_t *length )
{
	size_t		curpos = 0, lastpos = 0;
	float		fElapsedTime = 0.0f;
	qboolean		swallowmessages = true;
	static int	tdlastdemoframe = 0;
	byte		*userbuf = NULL;
	size_t		size = 0;
	byte		cmd;

	if( !cls.demofile )
	{
		CL_DemoCompleted();
		return false;
	}

	if( CL_DemoIsHeld( ))
	{
		demo.starttime += host.frametime;
		return false; // paused
	}

	if( cls.demoplayback == DEMO_QUAKE1 )
		return CL_DemoReadMessageQuake( buffer, length );

	do
	{
		qboolean	bSkipMessage = false;

		if( !cls.demofile ) break;
		curpos = FS_Tell( cls.demofile );

		if( !CL_ReadDemoCmdHeader( &cmd, &demo.timestamp ))
			return false;

		fElapsedTime = CL_GetDemoPlaybackClock() - demo.starttime;
		if( !cls.timedemo ) bSkipMessage = ((demo.timestamp - cl_serverframetime()) >= fElapsedTime) ? true : false;
		if( cls.changelevel ) demo.framecount = 1;

		// changelevel issues
		if( demo.framecount <= 2 && ( fElapsedTime - demo.timestamp ) > host.frametime )
			demo.starttime = CL_GetDemoPlaybackClock();

		// not ready for a message yet, put it back on the file.
		if( cmd != dem_norewind && cmd != dem_stop && bSkipMessage )
		{
			// never skip first message
			if( demo.framecount != 0 )
			{
				FS_Seek( cls.demofile, curpos, SEEK_SET );
				return false; // not time yet.
			}
		}

		// we already have the usercmd_t for this frame
		// don't read next usercmd_t so predicting will work properly
		if( cmd == dem_usercmd && lastpos != 0 && demo.framecount != 0 )
		{
			FS_Seek( cls.demofile, lastpos, SEEK_SET );
			return false; // not time yet.
		}

		// COMMAND HANDLERS
		switch( cmd )
		{
		case dem_jumptime:
			demo.starttime = CL_GetDemoPlaybackClock();
			return false; // time is changed, skip frame
		case dem_stop:
			CL_DemoMoveToNextSection();
			return false; // header is ended, skip frame
		case dem_userdata:
			FS_Read( cls.demofile, &size, sizeof( int ));
			userbuf = Mem_Malloc( cls.mempool, size );
			FS_Read( cls.demofile, userbuf, size );

			if( clgame.hInstance )
				clgame.dllFuncs.pfnDemo_ReadBuffer( size, userbuf );
			Mem_Free( userbuf );
			userbuf = NULL;
			break;
		case dem_usercmd:
			CL_ReadDemoUserCmd( false );
			lastpos = FS_Tell( cls.demofile );
			break;
		default:
			swallowmessages = false;
			break;
		}
	} while( swallowmessages );

	// If we are playing back a timedemo, and we've already passed on a
	//  frame update for this host_frame tag, then we'll just skip this message.
	if( cls.timedemo && ( tdlastdemoframe == host.framecount ))
	{
		FS_Seek( cls.demofile, FS_Tell ( cls.demofile ) - 5, SEEK_SET );
		return false;
	}

	tdlastdemoframe = host.framecount;

	if( !cls.demofile )
		return false;

	// if not on "LOADING" section, check a few things
	if( demo.entryIndex )
	{
		// We are now on the second frame of a new section,
		// if so, reset start time (unless in a timedemo)
		if( demo.framecount == 1 && !cls.timedemo )
		{
			// cheat by moving the relative start time forward.
			demo.starttime = CL_GetDemoPlaybackClock();
		}
	}

	demo.framecount++;
	CL_ReadDemoSequence( false );

	return CL_ReadRawNetworkData( buffer, length );
}

static void CL_DemoFindInterpolatedViewAngles( float t, float *frac, demoangle_t **prev, demoangle_t **next )
{
	int	i0, i1, imod;

	if( cls.timedemo ) return;

	imod = demo.angle_position - 1;
	i0 = (imod + 1) & ANGLE_MASK;
	i1 = (imod + 0) & ANGLE_MASK;

	if( demo.cmds[i0].starttime >= t )
	{
		for( int i = 0; i < ANGLE_BACKUP - 2; i++ )
		{
			float at = demo.cmds[imod & ANGLE_MASK].starttime;
			if( at == 0.0f ) break;

			if( at < t )
			{
				i0 = (imod + 1) & ANGLE_MASK;
				i1 = (imod + 0) & ANGLE_MASK;
				break;
			}
			imod--;
		}
	}

	*next = &demo.cmds[i0];
	*prev = &demo.cmds[i1];

	// avoid division by zero (probably this should never happens)
	if((*prev)->starttime == (*next)->starttime )
	{
		*prev = *next;
		*frac = 0.0f;
		return;
	}

	// time spans the two entries
	*frac = ( t - (*prev)->starttime ) / ((*next)->starttime - (*prev)->starttime );
	*frac = bound( 0.0f, *frac, 1.0f );
}

/*
==============
CL_DemoInterpolateAngles

We can predict or inpolate player movement with standed client code
but viewangles interpolate here
==============
*/
void CL_DemoInterpolateAngles( void )
{
	demoangle_t	*prev = NULL, *next = NULL;
	float		frac = 0.0f;

	if( cls.demoplayback == DEMO_QUAKE1 )
	{
		// manually select next & prev states
		next = &demo.cmds[(demo.angle_position - 0) & ANGLE_MASK];
		prev = &demo.cmds[(demo.angle_position - 1) & ANGLE_MASK];
		if( cl.skip_interp ) *prev = *next; // camera was teleported
		frac = cl.lerpFrac;
	}
	else
	{
		float curtime = (CL_GetDemoPlaybackClock() - demo.starttime) - host.frametime;
		if( curtime > demo.timestamp )
			curtime = demo.timestamp; // don't run too far

		CL_DemoFindInterpolatedViewAngles( curtime, &frac, &prev, &next );
	}

	if( prev && next )
	{
		vec4_t	q, q1, q2;

		AngleQuaternion( next->viewangles, q1, false );
		AngleQuaternion( prev->viewangles, q2, false );
		QuaternionSlerp( q2, q1, frac, q );
		QuaternionAngle( q, cl.viewangles );
	}
	else VectorCopy( cl.cmd.viewangles, cl.viewangles );
}

/*
==============
CL_FinishTimeDemo

show stats
==============
*/
static void CL_FinishTimeDemo( void )
{
	qboolean temp = host.allow_console;
	int	frames;
	double	time;

	cls.timedemo = false;

	// the first frame didn't count
	frames = (host.framecount - cls.td_startframe) - 1;
	time = host.realtime - cls.td_starttime;
	if( !time ) time = 1.0;

	host.allow_console = true;
	Con_Printf( "timedemo result: %i frames %5.3f seconds %5.3f fps\n", frames, time, frames / time );
	host.allow_console = temp;

	if( Sys_CheckParm( "-timedemo" ))
		CL_Quit_f();
}

/*
==============
CL_StopPlayback

Called when a demo file runs out, or the user starts a game
==============
*/
void CL_StopPlayback( void )
{
	if( !cls.demoplayback ) return;

	// release demofile
	FS_Close( cls.demofile );
	cls.demoplayback = false;
	demo.framecount = 0;
	cls.demofile = NULL;

	cls.olddemonum = Q_max( -1, cls.demonum - 1 );
	if( demo.directory.entries != NULL )
		Mem_Free( demo.directory.entries );
	cls.td_lastframe = host.framecount;
	demo.directory.numentries = 0;
	demo.directory.entries = NULL;
	demo.header.host_fps = 0.0;
	demo.entry = NULL;

	cls.demoname[0] = '\0';	// clear demoname too
	gameui.globals->demoname[0] = '\0';

	if( cls.timedemo )
		CL_FinishTimeDemo();

	if( cls.changedemo )
	{
		S_StopAllSounds( true );
		S_StopBackgroundTrack();
	}
	else
	{
		// let game known about demo state
		Cvar_DirectFullSet( &cl_background, "0", FCVAR_READ_ONLY );
		cls.state = ca_disconnected;
		memset( &cls.serveradr, 0, sizeof( cls.serveradr ) );
		cls.set_lastdemo = false;
		S_StopBackgroundTrack();
		cls.connect_time = 0;
		cls.demonum = -1;
		cls.signon = 0;

		// and finally clear the state
		CL_ClearState ();
	}
}

/*
==================
CL_GetDemoComment
==================
*/
int GAME_EXPORT CL_GetDemoComment( const char *demoname, char *comment )
{
	file_t		*demfile;
	demoheader_t	demohdr;
	demodirectory_t	directory;
	demoentry_t	entry;
	float		playtime = 0.0f;

	if( !comment ) return false;

	demfile = FS_Open( demoname, "rb", false );
	if( !demfile )
	{
		comment[0] = '\0';
		return false;
	}

	// read in the m_DemoHeader
	FS_Read( demfile, &demohdr, sizeof( demoheader_t ));

	if( demohdr.id != IDEMOHEADER )
	{
		FS_Close( demfile );
		Q_strncpy( comment, "<corrupted>", MAX_STRING );
		return false;
	}

	if( demohdr.net_protocol != PROTOCOL_VERSION ||
		demohdr.dem_protocol != DEMO_PROTOCOL )
	{
		FS_Close( demfile );
		Q_strncpy( comment, "<invalid protocol>", MAX_STRING );
		return false;
	}

	// now read in the directory structure.
	FS_Seek( demfile, demohdr.directory_offset, SEEK_SET );
	FS_Read( demfile, &directory.numentries, sizeof( int ));

	if( directory.numentries < 1 || directory.numentries > 1024 )
	{
		FS_Close( demfile );
		Q_strncpy( comment, "<corrupted>", MAX_STRING );
		return false;
	}

	for( int i = 0; i < directory.numentries; i++ )
	{
		FS_Read( demfile, &entry, sizeof( demoentry_t ));
		playtime += entry.playback_time;
	}

	// split comment to sections
	Q_strncpy( comment, demohdr.mapname, CS_SIZE );
	Q_strncpy( comment + CS_SIZE, demohdr.comment, CS_SIZE );
	Q_snprintf( comment + CS_SIZE * 2, CS_TIME, "%g sec", playtime );

	// all done
	FS_Close( demfile );

	return true;
}

/*
==================
CL_NextDemo

Called when a demo finishes
==================
*/
static qboolean CL_NextDemo( void )
{
	char	str[MAX_QPATH];

	if( cls.demonum == -1 )
		return false; // don't play demos
	S_StopAllSounds( true );

	if( !cls.demos[cls.demonum][0] || cls.demonum == MAX_DEMOS )
	{
		cls.demonum = 0;
		if( !cls.demos[cls.demonum][0] )
		{
			Con_Printf( "no demos listed with startdemos\n" );
			cls.demonum = -1;
			return false;
		}
	}

	Q_snprintf( str, MAX_STRING, "playdemo %s\n", cls.demos[cls.demonum] );
	Cbuf_InsertText( str );
	cls.demonum++;

	return true;
}

/*
==================
CL_CheckStartupDemos

queue demos loop after movie playing
==================
*/
void CL_CheckStartupDemos( void )
{
	if( !cls.demos_pending )
		return; // no demos in loop

	if( cls.movienum != -1 )
		return; // wait until movies finished

	if( GameState->nextstate != STATE_RUNFRAME || cls.demoplayback )
	{
		// commandline override
		cls.demos_pending = false;
		cls.demonum = -1;
		return;
	}

	// run demos loop in background mode
	Cvar_DirectSet( &v_dark, "1" );
	cls.demos_pending = false;
	cls.demonum = 0;
	CL_NextDemo ();
}

/*
==================
CL_DemoGetName
==================
*/
static void CL_DemoGetName( int lastnum, char *filename, size_t size )
{
	if( lastnum < 0 || lastnum > 9999 )
	{
		// bound
		Q_strncpy( filename, "demo9999", size );
		return;
	}

	Q_snprintf( filename, size, "demo%04d", lastnum );
}

/*
====================
CL_Record_f

record <demoname>
Begins recording a demo from the current position
====================
*/
void CL_Record_f( void )
{
	string		demoname, demopath;
	const char	*name;

	if( Cmd_Argc() == 1 )
	{
		name = "new";
	}
	else if( Cmd_Argc() == 2 )
	{
		name = Cmd_Argv( 1 );
	}
	else
	{
		Con_Printf( S_USAGE "record <demoname>\n" );
		return;
	}

	if( cls.demorecording )
	{
		Con_Printf( "Already recording.\n");
		return;
	}

	if( cls.demoplayback )
	{
		Con_Printf( "Can't record during demo playback.\n");
		return;
	}

	if( !cls.demoheader || cls.state != ca_active )
	{
		Con_Printf( "You must be in a level to record.\n");
		return;
	}

	if( !Q_stricmp( name, "new" ))
	{
		// scan for a free filename
		int n;
		for( n = 0; n < 10000; n++ )
		{
			CL_DemoGetName( n, demoname, sizeof( demoname ));
			Q_snprintf( demopath, sizeof( demopath ), "%s.dem", demoname );

			if( !FS_FileExists( demopath, true ))
				break;
		}

		if( n == 10000 )
		{
			Con_Printf( S_ERROR "no free slots for demo recording\n" );
			return;
		}
	}
	else Q_strncpy( demoname, name, sizeof( demoname ));

	// open the demo file
	Q_snprintf( demopath, sizeof( demopath ), "%s.dem", demoname );

	// make sure that old demo is removed
	if( FS_FileExists( demopath, false ))
		FS_Delete( demopath );

	Q_strncpy( cls.demoname, demoname, sizeof( cls.demoname ));
	Q_strncpy( gameui.globals->demoname, demoname, sizeof( gameui.globals->demoname ));

	CL_WriteDemoHeader( demopath );
}

static qboolean CL_ParseDemoHeader( const char *callee, const char *filename, file_t *f, demoheader_t *hdr, int32_t *numentries )
{
	if( FS_Read( f, hdr, sizeof( *hdr )) != sizeof( *hdr ) || hdr->id != IDEMOHEADER )
	{
		Con_Printf( S_ERROR "%s: %s is not in supported format or not a demo file\n", callee, filename );
		return false;
	}

	// force null terminate strings
	hdr->mapname[sizeof( hdr->mapname ) - 1] = 0;
	hdr->comment[sizeof( hdr->comment ) - 1] = 0;
	hdr->gamedir[sizeof( hdr->gamedir ) - 1] = 0;

	if( hdr->dem_protocol != DEMO_PROTOCOL )
	{
		Con_Printf( S_ERROR "%s: demo protocol outdated (%i should be %i)\n",
			callee, hdr->net_protocol, DEMO_PROTOCOL );
		return false;
	}

	if( hdr->net_protocol != PROTOCOL_VERSION && hdr->net_protocol != PROTOCOL_GOLDSRC_VERSION_DEMO )
	{
		Con_Printf( S_ERROR "%s: net protocol outdated (%i should be %i or %i)\n",
			callee, hdr->net_protocol, PROTOCOL_VERSION, PROTOCOL_GOLDSRC_VERSION );
		return false;
	}

	if( FS_Seek( f, hdr->directory_offset, SEEK_SET ) < 0
		|| FS_Read( f, numentries, sizeof( *numentries )) != sizeof( *numentries ))
	{
		Con_Printf( S_ERROR "%s: can't find directory offset in %s, demo file corrupted\n",
			callee, filename );
		return false;
	}

	if(( *numentries < 1 ) || ( *numentries > 1024 ))
	{
		Con_Printf( S_ERROR "%s: demo have bogus # of directory entries: %i\n",
			callee, *numentries );
		return false;
	}

	return true;
}

/*
====================
CL_PlayDemo_f

playdemo <demoname>
====================
*/
void CL_PlayDemo_f( void )
{
	char	filename[MAX_QPATH];
	char	demoname[MAX_QPATH];
	int	ident;

	if( Cmd_Argc() < 2 )
	{
		Con_Printf( S_USAGE "%s <demoname>\n", Cmd_Argv( 0 ));
		return;
	}

	if( cls.demoplayback )
		CL_StopPlayback();

	if( cls.demorecording )
	{
		Con_Printf( "Can't playback during demo record.\n");
		return;
	}

	Q_strncpy( demoname, Cmd_Argv( 1 ), sizeof( demoname ));
	COM_StripExtension( demoname );
	Q_snprintf( filename, sizeof( filename ), "%s.dem", demoname );

	// hidden parameter
	if( Cmd_Argc() > 2 )
		cls.set_lastdemo = Q_atoi( Cmd_Argv( 2 ));

	// member last demo
	if( cls.set_lastdemo )
		Cvar_Set( "lastdemo", demoname );

	if( !FS_FileExists( filename, true ))
	{
		Con_Printf( S_ERROR "couldn't open %s\n", filename );
		CL_DemoAborted();
		return;
	}

	cls.demofile = FS_Open( filename, "rb", true );
	Q_strncpy( cls.demoname, demoname, sizeof( cls.demoname ));
	Q_strncpy( gameui.globals->demoname, demoname, sizeof( gameui.globals->demoname ));

	FS_Read( cls.demofile, &ident, sizeof( int ));
	FS_Seek( cls.demofile, 0, SEEK_SET ); // rewind back to start
	cls.forcetrack = 0;

	// check for quake demos
	if( ident != IDEMOHEADER )
	{
		int	c, neg = false;

		demo.header.host_fps = host_maxfps.value;

		while(( c = FS_Getc( cls.demofile )) != '\n' )
		{
			if( c == '-' ) neg = true;
			else cls.forcetrack = cls.forcetrack * 10 + (c - '0');
		}

		if( neg ) cls.forcetrack = -cls.forcetrack;
		CL_DemoStartPlayback( DEMO_QUAKE1 );
		cls.net_protocol = PROTO_QUAKE;
		return; // quake demo is started
	}

	// read in the demo header
	if( !CL_ParseDemoHeader( Cmd_Argv( 0 ), filename, cls.demofile, &demo.header, &demo.directory.numentries ))
	{
		CL_DemoAborted();
		return;
	}

	// allocate demo entries
	demo.directory.entries = Mem_Malloc( cls.mempool, sizeof( *demo.directory.entries ) * demo.directory.numentries );

	for( int i = 0; i < demo.directory.numentries; i++ )
	{
		demoentry_t *entry = &demo.directory.entries[i];

		if( FS_Read( cls.demofile, entry, sizeof( *entry )) != sizeof( *entry ))
		{
			Con_Printf( S_ERROR "%s: demo entry %i of %s corrupted", Cmd_Argv( 0 ), i, filename );
			CL_DemoAborted();
			return;
		}

		entry->description[sizeof( entry->description ) - 1] = 0;
	}

	demo.entryIndex = 0;
	demo.entry = &demo.directory.entries[demo.entryIndex];

	FS_Seek( cls.demofile, demo.entry->offset, SEEK_SET );

	CL_DemoStartPlayback( DEMO_XASH3D );

	// must be after DemoStartPlayback, as CL_Disconnect_f resets the protocol
	cls.net_protocol = CL_GetProtocolFromDemo( demo.header.net_protocol );

	// g-cont. is this need?
	Q_strncpy( cls.servername, demoname, sizeof( cls.servername ));

	// begin a playback demo
}

/*
====================
CL_TimeDemo_f

timedemo <demoname>
====================
*/
void CL_TimeDemo_f( void )
{
	CL_PlayDemo_f ();

	// cls.td_starttime will be grabbed at the second frame of the demo, so
	// all the loading time doesn't get counted
	cls.timedemo = true;
	cls.td_starttime = host.realtime;
	cls.td_startframe = host.framecount;
	cls.td_lastframe = -1;		// get a new message this frame
}

/*
==================
CL_StartDemos_f
==================
*/
void CL_StartDemos_f( void )
{
	if( cls.key_dest != key_menu )
	{
		Con_Printf( "'startdemos' is not valid from the console\n" );
		return;
	}

	int c = Cmd_Argc() - 1;
	if( c > MAX_DEMOS )
	{
		Con_DPrintf( S_WARN "%s: max %i demos in demoloop\n", __func__, MAX_DEMOS );
		c = MAX_DEMOS;
	}

	Con_Printf( "%i demo%s in loop\n", c, (c > 1) ? "s" : "" );

	for( int i = 1; i < c + 1; i++ )
		Q_strncpy( cls.demos[i-1], Cmd_Argv( i ), sizeof( cls.demos[0] ));
	cls.demos_pending = true;
}

/*
==================
CL_Demos_f

Return to looping demos
==================
*/
void CL_Demos_f( void )
{
	if( cls.key_dest != key_menu )
	{
		Con_Printf( "'demos' is not valid from the console\n" );
		return;
	}

	// demos loop are not running
	if( cls.olddemonum == -1 )
		return;

	cls.demonum = cls.olddemonum;

	// run demos loop in background mode
	if( !SV_Active() && !cls.demoplayback )
		CL_NextDemo ();
}


/*
====================
CL_Stop_f

stop any client activity
====================
*/
void CL_Stop_f( void )
{
	// stop all
	CL_StopRecord();
	CL_StopPlayback();
	SCR_StopCinematic();

	// stop background track that was runned from the console
	if( !SV_Active( ))
	{
		S_StopBackgroundTrack();
	}
}

void CL_ListDemo_f( void )
{
	demoheader_t hdr;
	int32_t num_entries;
	file_t *f;
	char filename[MAX_QPATH];
	char demoname[MAX_QPATH];

	if( Cmd_Argc() < 2 )
	{
		Con_Printf( S_USAGE "%s <demoname>\n", Cmd_Argv( 0 ));
		return;
	}

	Q_strncpy( demoname, Cmd_Argv( 1 ), sizeof( demoname ));
	COM_StripExtension( demoname );
	Q_snprintf( filename, sizeof( filename ), "%s.dem", demoname );

	f = FS_Open( filename, "rb", true );
	if( !f )
	{
		Con_Printf( S_ERROR "couldn't open %s\n", filename );
		return;
	}

	if( !CL_ParseDemoHeader( Cmd_Argv( 0 ), filename, f, &hdr, &num_entries ))
	{
		FS_Close( f );
		return;
	}

	Con_Printf( "Demo contents for %s:\n"
		"\tProtocol: %i net/%i demo\n"
		"\tFPS: %g\n"
		"\tMap: %s\n"
		"\tComment: %s\n"
		"\tGame: %s\n",
		filename, hdr.net_protocol, hdr.dem_protocol, hdr.host_fps, hdr.mapname,
		hdr.comment, hdr.gamedir );

	for( int i = 0; i < num_entries; i++ )
	{
		demoentry_t entry;

		Con_Printf( "Demo entry #%i:\n", i );

		if( FS_Read( f, &entry, sizeof( entry )) != sizeof( entry ))
		{
			Con_Printf( S_ERROR "can't read demo entry\n" );
			FS_Close( f );
			return;
		}

		entry.description[sizeof( entry.description ) - 1] = 0;

		if( entry.entrytype == DEMO_STARTUP )
		{
			// startup entries don't have anything useful
			Con_Printf( "\tEntry type: " S_YELLOW "startup" S_DEFAULT "\n" );
		}
		else
		{
			Con_Printf( "\tEntry type: " S_GREEN "normal" S_DEFAULT " (%i)\n"
				"\tEntry playback time/frames: %.2f seconds/%i frames\n"
				"\tEntry flags: 0x%x\n"
				"\tEntry description: %s\n",
				entry.entrytype, entry.playback_time, entry.playback_frames,
				entry.flags, entry.description );
		}
	}

	FS_Close( f );
}

/*
=======================================================================

DEMO TOOLS

transport (pause / step / skip / seek / loop / speed)
cameras   (free / tripod / third person / chase / camera path)
visuals   (path + trail drawing, hide HUD, hide viewmodel)

Everything is a console command, so a menu is just buttons that run them.
One clock (CL_DemoGetTime) drives everything.
One camera hook (CL_DemoCameraOverride) is called from cl_view.c.

=======================================================================
*/
extern convar_t sys_timescale;	// host.c
extern convar_t m_pitch;		// input.c
extern convar_t m_yaw;		// input.c

#define DT_MAXKEYS	256
#define DT_MAXTRAIL	4096
#define DT_MAXSCAN	8192

typedef enum
{
	DTCAM_POV = 0,	// normal recorded view
	DTCAM_FREE,	// fly around
	DTCAM_TRIPOD,	// fixed position, looks at the target
	DTCAM_THIRD,	// behind the target, follows the recorded view angles
	DTCAM_CHASE,	// behind the target, follows its movement direction
} dtcam_t;

typedef struct
{
	float	time;		// demo time in seconds
	vec3_t	org;
	vec3_t	ang;
	float	fov;
} dtkey_t;

typedef struct
{
	float	time;
	vec3_t	org;
} dttrail_t;

static struct
{
	// transport
	int		stepframes;	// frames left before pausing again
	qboolean	seek_active;
	qboolean	seek_restarting;	// waiting for the restarted demo to be running
	qboolean	seek_sawload;	// restart: we saw the demo reloading
	qboolean	seek_applied;	// the fast-forward shift was applied, waiting for parse
	qboolean	seek_repause;
	float		seek_target;
	int		seek_tries;
	int		seek_wait;
	double		seek_expire;
	string		seek_name;

	// A-B loop
	qboolean	loop;
	float		loop_a, loop_b;

	// camera
	dtcam_t		mode;
	vec3_t		org, ang, vel;	// virtual camera
	float		fov;
	vec3_t		out_org, out_ang;	// what was rendered last (any mode)
	float		out_fov;
	qboolean	have_out;
	qboolean	mouse_primed;	// cursor was centered, deltas are valid
	int		target;		// entity index to follow, 0 = recorded player
	double		lasttime;
	int		lastframe;
	float		chase_yaw;
	vec3_t		chase_last;
	qboolean	chase_valid;

	// path
	dtkey_t		keys[DT_MAXKEYS];
	int		numkeys;
	qboolean	path_play;

	// trail
	dttrail_t	trail[DT_MAXTRAIL];
	int		trail_head;
	int		trail_count;
	int		trail_target;

	// route pre-scan (whole route of the target, read ahead by fast-forwarding the demo)
	dttrail_t	scan[DT_MAXSCAN];
	int		scan_count;
	qboolean	scan_pending;	// waiting for the rewind to the start
	qboolean	scan_active;
	qboolean	scan_sampled;	// sample taken this step, clock may advance
	int		scan_target;
	float		scan_step;
	float		scan_return;	// where to go back to afterwards
	qboolean	scan_repause;
	float		scan_lasttime;
	int		scan_stuck;
} tools;

// readouts (the engine writes them, a menu reads them)
static CVAR_DEFINE_AUTO( demo_time, "0", 0, "current demo position in seconds (read only)" );
static CVAR_DEFINE_AUTO( demo_length, "0", 0, "total demo length in seconds (read only)" );
static CVAR_DEFINE_AUTO( demo_paused, "0", 0, "1 while the demo is paused (read only)" );

// settings
static CVAR_DEFINE_AUTO( demo_ui_nopause, "1", FCVAR_ARCHIVE, "1 = opening the console or a menu does not pause the demo" );
static CVAR_DEFINE_AUTO( demo_freespeed, "400", FCVAR_ARCHIVE, "free camera speed in units per second" );
static CVAR_DEFINE_AUTO( demo_freeaccel, "10", FCVAR_ARCHIVE, "free camera smoothing, 0 = instant" );
static CVAR_DEFINE_AUTO( demo_freesens, "1", FCVAR_ARCHIVE, "free camera mouse sensitivity multiplier" );
static CVAR_DEFINE_AUTO( demo_camfov, "0", 0, "camera fov, 0 = use the recorded fov" );
static CVAR_DEFINE_AUTO( demo_camroll, "0", 0, "camera roll in degrees" );
static CVAR_DEFINE_AUTO( demo_camdist, "120", FCVAR_ARCHIVE, "distance behind the target for third and chase cameras" );
static CVAR_DEFINE_AUTO( demo_camheight, "17", FCVAR_ARCHIVE, "height above the target origin that the cameras aim at" );
static CVAR_DEFINE_AUTO( demo_camsmooth, "6", FCVAR_ARCHIVE, "tripod and chase smoothing, 0 = instant" );
static CVAR_DEFINE_AUTO( demo_entmode, "0", 0, "entity filter: 0 all, 1 players only, 2 selected player only, 3 radius around target, 4 players + radius, 5 none" );
static CVAR_DEFINE_AUTO( demo_radius, "512", 0, "radius for the entity filter modes 3 and 4" );
static CVAR_DEFINE_AUTO( demo_hidehud, "0", 0, "hide the whole HUD during demo playback" );
static CVAR_DEFINE_AUTO( demo_hideviewmodel, "0", 0, "hide the weapon model during demo playback" );
static CVAR_DEFINE_AUTO( demo_pathshow, "1", 0, "draw the camera path (hidden with demo_hidehud)" );
static CVAR_DEFINE_AUTO( demo_trail, "0", 0, "draw the trail of the target (hidden with demo_hidehud)" );
static CVAR_DEFINE_AUTO( demo_route, "1", 0, "draw the scanned route of the target (see demo_scan)" );
static CVAR_DEFINE_AUTO( demo_traillen, "10", 0, "trail length in seconds, 0 = everything recorded" );

/*
=================
small math helpers
=================
*/
static float DT_AngleDiff( float a, float b )
{
	float d = fmodf( a - b, 360.0f );

	if( d > 180.0f ) d -= 360.0f;
	if( d < -180.0f ) d += 360.0f;

	return d;
}

static float DT_DistSq( const vec3_t a, const vec3_t b )
{
	return ( a[0] - b[0] ) * ( a[0] - b[0] ) + ( a[1] - b[1] ) * ( a[1] - b[1] ) + ( a[2] - b[2] ) * ( a[2] - b[2] );
}

static float DT_Blend( float rate, float frametime )
{
	// frame rate independent exponential smoothing, rate <= 0 means no smoothing
	if( rate <= 0.0f ) return 1.0f;
	return 1.0f - expf( -rate * frametime );
}

static void DT_AimAngles( const vec3_t from, const vec3_t to, vec3_t ang )
{
	vec3_t	d;
	float	flat;

	VectorSubtract( to, from, d );
	flat = sqrtf( d[0] * d[0] + d[1] * d[1] );

	ang[YAW] = RAD2DEG( atan2f( d[1], d[0] ));
	ang[PITCH] = -RAD2DEG( atan2f( d[2], flat )); // positive pitch looks down
	ang[ROLL] = 0.0f;
}

static void DT_SlerpAngles( const vec3_t from, const vec3_t to, float frac, vec3_t out )
{
	vec4_t	q1, q2, q;

	AngleQuaternion( from, q1, false );
	AngleQuaternion( to, q2, false );
	QuaternionSlerp( q1, q2, frac, q );
	QuaternionAngle( q, out );
}

/*
=================
CL_DemoGetLength

total length in seconds
=================
*/
static float CL_DemoGetLength( void )
{
	float	len = 0.0f;

	if( cls.demoplayback != DEMO_XASH3D || !demo.directory.entries )
		return 0.0f;

	for( int i = 0; i < demo.directory.numentries; i++ )
	{
		if( demo.directory.entries[i].entrytype == DEMO_NORMAL )
			len += demo.directory.entries[i].playback_time;
	}

	return len;
}

/*
=================
CL_DemoGetTime

THE demo clock: seconds from the start of the demo.
smooth every frame, frozen while paused, follows skips
=================
*/
static float CL_DemoGetTime( void )
{
	float	t = 0.0f, elapsed;
	float	len = CL_DemoGetLength();

	if( cls.demoplayback != DEMO_XASH3D || !demo.directory.entries || demo.entryIndex < 1 )
		return 0.0f;

	for( int i = 0; i < demo.entryIndex && i < demo.directory.numentries; i++ )
		t += demo.directory.entries[i].playback_time;

	elapsed = CL_GetDemoPlaybackClock() - demo.starttime;
	if( elapsed < 0.0f ) elapsed = 0.0f;

	return bound( 0.0f, t + elapsed, len );
}

/*
=================
CL_DemoIsHeld

true when the demo reader must not read messages.
(called from CL_DemoReadMessage, replaces its old inline condition)
=================
*/
static qboolean CL_DemoIsHeld( void )
{
	if( cl.paused && !cl.background )
		return true;

	// by default the console and menus don't stop the demo,
	// so the control panel and the camera keep working
	if( demo_ui_nopause.value )
		return false;

	return ( !cl.background && cls.key_dest != key_game ) || cls.key_dest == key_console;
}

static qboolean DT_CheckPlaying( void )
{
	if( cls.demoplayback )
		return true;

	Con_Printf( "Not playing a demo.\n" );
	return false;
}

static qboolean DT_CheckSeekable( void )
{
	if( !DT_CheckPlaying( ))
		return false;

	if( cls.demoplayback != DEMO_XASH3D || cls.timedemo || !demo.directory.entries )
	{
		Con_Printf( S_ERROR "seeking is only supported for Xash3D demos.\n" );
		return false;
	}

	return true;
}

static void DT_ClearTrail( void )
{
	tools.trail_head = 0;
	tools.trail_count = 0;
}

/*
=================
DT_SeekTo

absolute seek.
forward: shift the demo clock, the reader catches up by itself
backward: restart the demo, then shift forward (demos are a delta stream)
=================
*/
static void DT_SeekTo( float target )
{
	float	length = CL_DemoGetLength();
	float	now = CL_DemoGetTime();

	tools.scan_active = false; // any seek cancels a running scan

	// never run into dem_stop, that would end the demo
	target = bound( 0.0f, target, Q_max( 0.0f, length - 0.25f ));

	if( !tools.seek_active )
		tools.seek_repause = cl.paused;

	tools.seek_active = true;
	tools.seek_applied = false;
	tools.seek_target = target;
	tools.seek_tries = 0;
	tools.seek_wait = 0;
	tools.seek_expire = host.realtime + 60.0;
	tools.stepframes = 0;

	if( tools.seek_restarting )
		return; // already restarting, just retarget

	if( target >= now )
	{
		Con_Printf( "seek to %.2f\n", target ); // forward, handled in CL_DemoFrame
		return;
	}

	Con_Printf( "seek to %.2f (backwards: the demo reloads)\n", target );

	// backward: the demo restarts, keep the console open and let it play until we reach the target
	dt_keepconsole = ( cls.key_dest == key_console );
	cl.paused = false;
	Q_strncpy( tools.seek_name, cls.demoname, sizeof( tools.seek_name ));
	tools.seek_restarting = true;
	tools.seek_sawload = false;
	DT_ClearTrail();

	Cbuf_InsertText( va( "playdemo \"%s\"\n", tools.seek_name ));
}

static void DT_SeekCancel( void )
{
	dt_keepconsole = false;
	tools.scan_pending = false;
	tools.seek_active = false;
	tools.seek_restarting = false;
	tools.seek_applied = false;
}

/*
=================
DT_SeekFrame

runs every frame from CL_DemoFrame
=================
*/
static void DT_SeekFrame( void )
{
	float	now, delta;

	if( !tools.seek_active )
		return;

	// while seeking the demo must run, whatever the pause state was: the pause is restored on arrival
	cl.paused = false;

	if( dt_keepconsole && cls.key_dest != key_console )
		Key_SetKeyDest( key_console );

	if( host.realtime > tools.seek_expire )
	{
		DT_SeekCancel();
		return;
	}

	if( tools.seek_restarting )
	{
		// wait until we have seen the reload, and the new demo is really running
		if( cls.demoplayback != DEMO_XASH3D || cls.state != ca_active || demo.entryIndex < 1 )
		{
			tools.seek_sawload = true;
			tools.seek_wait = 0;
			return;
		}

		if( !tools.seek_sawload || ++tools.seek_wait < 5 || demo.framecount < 3 )
			return;

		if( Q_strcmp( cls.demoname, tools.seek_name ))
		{
			DT_SeekCancel(); // another demo was started
			return;
		}

		tools.seek_restarting = false;
		tools.seek_applied = false;
	}

	if( cls.demoplayback != DEMO_XASH3D )
	{
		DT_SeekCancel();
		return;
	}

	now = CL_DemoGetTime();
	delta = tools.seek_target - now;

	if( !tools.seek_applied )
	{
		if( delta > 0.02f && tools.seek_tries < 100 )
		{
			demo.starttime -= delta;	// the reader will catch up on the next frame
			tools.seek_applied = true;
			tools.seek_tries++;

			if( cl.paused )
				cl.paused = false;	// run until the messages are parsed
			return;
		}
	}
	else
	{
		if( CL_DemoIsHeld( ))
			return;

		if( delta > 0.05f && tools.seek_tries < 100 )
		{
			// a section boundary reset the clock, push again
			tools.seek_applied = false;
			return;
		}
	}

	// arrived: throw away the sound and effect spam from the skipped messages
	S_StopAllSounds( true );
	CL_ClearEffects();
	DT_ClearTrail();
	tools.seek_active = false;
	dt_keepconsole = false;

	if( !tools.scan_pending )
		Con_Printf( "seek done at %.2f\n", CL_DemoGetTime( ));

	if( tools.scan_pending )
	{
		// we are at the start of the demo: begin the route scan
		float len = CL_DemoGetLength();

		tools.scan_pending = false;
		tools.scan_active = true;
		tools.scan_sampled = false;
		tools.scan_count = 0;
		tools.scan_lasttime = -1.0f;
		tools.scan_stuck = 0;
		tools.scan_step = Q_max( 0.2f, len / ( DT_MAXSCAN - 16 ));
		cl.paused = false;
		return;
	}

	if( tools.seek_repause )
		cl.paused = true;
}

/*
=================
transport commands
=================
*/
static void DT_Pause_f( void )
{
	if( !DT_CheckPlaying( ))
		return;

	if( Cmd_Argc() > 1 )
		cl.paused = Q_atoi( Cmd_Argv( 1 )) ? true : false;
	else cl.paused = !cl.paused;

	tools.stepframes = 0;

	if( cl.paused ) Con_Printf( "demo paused at %.2f\n", CL_DemoGetTime( ));
	else Con_Printf( "demo playing\n" );

	if( tools.seek_active )
		tools.seek_repause = cl.paused;
}

static void DT_Step_f( void )
{
	int	n = 1;

	if( !DT_CheckPlaying( ))
		return;

	if( Cmd_Argc() > 1 )
		n = bound( 1, Q_atoi( Cmd_Argv( 1 )), 600 );

	tools.stepframes = n;
	cl.paused = false;

	Con_Printf( "stepping %i frame%s\n", n, n == 1 ? "" : "s" );
}

static void DT_Skip_f( void )
{
	float	base;

	if( !DT_CheckSeekable( ))
		return;

	if( Cmd_Argc() < 2 )
	{
		Con_Printf( S_USAGE "demo_skip <seconds> (negative goes back)\n" );
		return;
	}

	// pressing the key several times adds up
	base = tools.seek_active ? tools.seek_target : CL_DemoGetTime();
	DT_SeekTo( base + Q_atof( Cmd_Argv( 1 )));
}

static void DT_Seek_f( void )
{
	if( !DT_CheckSeekable( ))
		return;

	if( Cmd_Argc() < 2 )
	{
		Con_Printf( S_USAGE "demo_seek <seconds>\n" );
		return;
	}

	DT_SeekTo( Q_atof( Cmd_Argv( 1 )));
}

static void DT_Speed_f( void )
{
	if( Cmd_Argc() < 2 )
	{
		Con_Printf( "demo speed is %g (demo_speed <0.05 - 8>)\n", sys_timescale.value );
		return;
	}

	Cvar_DirectSetValue( &sys_timescale, bound( 0.05f, Q_atof( Cmd_Argv( 1 )), 8.0f ));
	Con_Printf( "demo speed %g\n", sys_timescale.value );
}

/*
demo_loop <a> <b>   loop between two times
demo_loop           toggle the loop
demo_loop a|b       use the current time as the loop start / end
*/
static void DT_Loop_f( void )
{
	if( !DT_CheckPlaying( ))
		return;

	if( Cmd_Argc() >= 3 )
	{
		tools.loop_a = Q_atof( Cmd_Argv( 1 ));
		tools.loop_b = Q_atof( Cmd_Argv( 2 ));
		tools.loop = tools.loop_b > tools.loop_a;
	}
	else if( Cmd_Argc() == 2 && !Q_stricmp( Cmd_Argv( 1 ), "a" ))
	{
		tools.loop_a = CL_DemoGetTime();
		if( tools.loop_b <= tools.loop_a ) tools.loop = false;
	}
	else if( Cmd_Argc() == 2 && !Q_stricmp( Cmd_Argv( 1 ), "b" ))
	{
		tools.loop_b = CL_DemoGetTime();
		tools.loop = tools.loop_b > tools.loop_a;
	}
	else if( Cmd_Argc() == 2 && !Q_stricmp( Cmd_Argv( 1 ), "off" ))
	{
		tools.loop = false;
	}
	else tools.loop = !tools.loop && tools.loop_b > tools.loop_a;

	Con_Printf( "loop %s (%.2f - %.2f)\n", tools.loop ? "ON" : "off", tools.loop_a, tools.loop_b );
}

static int DT_TargetIndex( void );

/*
demo_scan          read the whole route of the current target (rewinds the demo, then returns here)
demo_scan cancel   stop
*/
static void DT_Scan_f( void )
{
	if( Cmd_Argc() > 1 && !Q_stricmp( Cmd_Argv( 1 ), "cancel" ))
	{
		if( tools.scan_active || tools.scan_pending )
		{
			tools.scan_active = false;
			tools.scan_pending = false;
			DT_SeekTo( tools.scan_return );
			tools.seek_repause = tools.scan_repause;
		}
		return;
	}

	if( !DT_CheckSeekable( ) || tools.scan_active || tools.scan_pending )
		return;

	tools.scan_target = DT_TargetIndex();
	tools.scan_return = CL_DemoGetTime();
	tools.scan_repause = cl.paused;
	tools.scan_count = 0;
	tools.scan_pending = true;

	Con_Printf( "scanning the route of entity %i, the demo will rewind and fast-forward once...\n", tools.scan_target );

	DT_SeekTo( 0.0f );
	tools.seek_repause = false;
}

static void DT_Info_f( void )
{
	if( !DT_CheckPlaying( ))
		return;

	Con_Printf( "time %.2f / %.2f, %s, speed %g, loop %s (%.2f - %.2f)\n", CL_DemoGetTime(), CL_DemoGetLength(),
		cl.paused ? "paused" : "playing", sys_timescale.value, tools.loop ? "on" : "off", tools.loop_a, tools.loop_b );
	Con_Printf( "camera mode %i, target %i, %i path keys, path %s\n", tools.mode, tools.target,
		tools.numkeys, tools.path_play ? "playing" : "stopped" );
}

/*
=================
camera helpers
=================
*/
static qboolean DT_EntityOrigin( int idx, vec3_t out )
{
	cl_entity_t	*ent;

	if( idx <= 0 || idx >= clgame.maxEntities || !clgame.entities )
		return false;

	ent = &clgame.entities[idx];
	VectorCopy( ent->origin, out );

	return true;
}

static int DT_TargetIndex( void )
{
	return tools.target > 0 ? tools.target : cl.viewentity;
}

static void DT_SetMode( dtcam_t mode )
{
	if( !DT_CheckPlaying( ))
		return;

	// start from whatever is on screen right now, so there is no jump
	if( tools.have_out )
	{
		VectorCopy( tools.out_org, tools.org );
		VectorCopy( tools.out_ang, tools.ang );
		tools.fov = tools.out_fov;
	}

	VectorClear( tools.vel );
	tools.chase_valid = false;
	tools.mouse_primed = false;
	tools.mode = mode;
	tools.path_play = false;

	{
		static const char *names[] = { "recorded view", "free", "tripod", "third person", "chase" };

		Con_Printf( "camera: %s\n", names[mode] );
	}
}

static void DT_Pov_f( void ) { DT_SetMode( DTCAM_POV ); }

static void DT_Free_f( void )
{
	DT_SetMode( tools.mode == DTCAM_FREE ? DTCAM_POV : DTCAM_FREE );
	if( tools.mode == DTCAM_FREE )
		Con_Printf( "free camera: WASD move, SPACE up, CTRL down, SHIFT fast, ALT slow, mouse look\n" );
}

static void DT_Tripod_f( void ) { DT_SetMode( tools.mode == DTCAM_TRIPOD ? DTCAM_POV : DTCAM_TRIPOD ); }

static void DT_Third_f( void )
{
	if( Cmd_Argc() > 1 ) Cvar_DirectSetValue( &demo_camdist, Q_atof( Cmd_Argv( 1 )));
	DT_SetMode( DTCAM_THIRD );
}

static void DT_Chase_f( void )
{
	if( Cmd_Argc() > 1 ) Cvar_DirectSetValue( &demo_camdist, Q_atof( Cmd_Argv( 1 )));
	DT_SetMode( DTCAM_CHASE );
}

static int DT_NextPlayer( int from, int dir )
{
	int	count = cl.maxclients;

	if( count <= 0 ) return 0;

	for( int i = 1; i <= count; i++ )
	{
		int idx = from + dir * i;

		while( idx < 1 ) idx += count;
		while( idx > count ) idx -= count;

		if( cl.players[idx - 1].name[0] )
			return idx;
	}

	return 0;
}

/*
demo_target me | <entity> | next | prev
*/
static void DT_Target_f( void )
{
	const char *arg;

	if( Cmd_Argc() < 2 )
	{
		Con_Printf( "target is %i (0 = recorded player). usage: demo_target me|next|prev|<entity>\n", tools.target );
		return;
	}

	arg = Cmd_Argv( 1 );

	if( !Q_stricmp( arg, "me" )) tools.target = 0;
	else if( !Q_stricmp( arg, "next" )) tools.target = DT_NextPlayer( DT_TargetIndex(), 1 );
	else if( !Q_stricmp( arg, "prev" )) tools.target = DT_NextPlayer( DT_TargetIndex(), -1 );
	else tools.target = bound( 0, Q_atoi( arg ), Q_max( 0, clgame.maxEntities - 1 ));

	tools.chase_valid = false;
	DT_ClearTrail();

	Con_Printf( "target is %i%s\n", DT_TargetIndex(), tools.target ? "" : " (recorded player)" );
}

/*
=================
camera path

keys are tied to the demo clock. position: catmull-rom through the keys,
angles: slerp, fov: linear
=================
*/
static void DT_PathEval( float t, vec3_t org, vec3_t ang, float *fov )
{
	int	i, i0, i2, i3;
	float	u, span;
	const dtkey_t *k0, *k1, *k2, *k3;

	if( t <= tools.keys[0].time || tools.numkeys == 1 )
	{
		VectorCopy( tools.keys[0].org, org );
		VectorCopy( tools.keys[0].ang, ang );
		*fov = tools.keys[0].fov;
		return;
	}

	if( t >= tools.keys[tools.numkeys - 1].time )
	{
		i = tools.numkeys - 1;
		VectorCopy( tools.keys[i].org, org );
		VectorCopy( tools.keys[i].ang, ang );
		*fov = tools.keys[i].fov;
		return;
	}

	for( i = 0; i < tools.numkeys - 2; i++ )
	{
		if( t < tools.keys[i + 1].time )
			break;
	}

	i0 = Q_max( 0, i - 1 );
	i2 = i + 1;
	i3 = Q_min( tools.numkeys - 1, i + 2 );

	k0 = &tools.keys[i0];
	k1 = &tools.keys[i];
	k2 = &tools.keys[i2];
	k3 = &tools.keys[i3];

	span = k2->time - k1->time;
	u = span > 0.0001f ? ( t - k1->time ) / span : 0.0f;
	u = bound( 0.0f, u, 1.0f );

	for( int j = 0; j < 3; j++ )
	{
		float p0 = k0->org[j], p1 = k1->org[j], p2 = k2->org[j], p3 = k3->org[j];

		org[j] = 0.5f * (( 2.0f * p1 ) + ( -p0 + p2 ) * u + ( 2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 ) * u * u
			+ ( -p0 + 3.0f * p1 - 3.0f * p2 + p3 ) * u * u * u );
	}

	DT_SlerpAngles( k1->ang, k2->ang, u, ang );
	*fov = k1->fov + ( k2->fov - k1->fov ) * u;
}

static void DT_PathAdd_f( void )
{
	dtkey_t	key;
	int	pos;
	float	t;

	if( !DT_CheckPlaying( ))
		return;

	if( !tools.have_out )
	{
		Con_Printf( "no camera yet, wait for the first frame.\n" );
		return;
	}

	t = ( Cmd_Argc() > 1 ) ? Q_atof( Cmd_Argv( 1 )) : CL_DemoGetTime();

	key.time = t;
	VectorCopy( tools.out_org, key.org );
	VectorCopy( tools.out_ang, key.ang );
	key.ang[ROLL] = tools.out_ang[ROLL];
	key.fov = tools.out_fov;

	// replace a key at the same time
	for( pos = 0; pos < tools.numkeys; pos++ )
	{
		if( fabsf( tools.keys[pos].time - t ) < 0.02f )
		{
			tools.keys[pos] = key;
			Con_Printf( "cam path key %i replaced at %.2f\n", pos, t );
			return;
		}
	}

	if( tools.numkeys >= DT_MAXKEYS )
	{
		Con_Printf( S_ERROR "too many path keys (%i)\n", DT_MAXKEYS );
		return;
	}

	for( pos = 0; pos < tools.numkeys && tools.keys[pos].time < t; pos++ );

	memmove( &tools.keys[pos + 1], &tools.keys[pos], ( tools.numkeys - pos ) * sizeof( dtkey_t ));
	tools.keys[pos] = key;
	tools.numkeys++;

	Con_Printf( "cam path key %i added at %.2f (%i keys)\n", pos, t, tools.numkeys );
}

static void DT_PathRemove_f( void )
{
	int	n = -1;

	if( !tools.numkeys )
		return;

	if( Cmd_Argc() > 1 ) n = Q_atoi( Cmd_Argv( 1 ));
	else
	{
		// nearest to now
		float best = 1e9f, t = CL_DemoGetTime();

		for( int i = 0; i < tools.numkeys; i++ )
		{
			if( fabsf( tools.keys[i].time - t ) < best )
			{
				best = fabsf( tools.keys[i].time - t );
				n = i;
			}
		}
	}

	if( n < 0 || n >= tools.numkeys )
	{
		Con_Printf( S_ERROR "no such key\n" );
		return;
	}

	memmove( &tools.keys[n], &tools.keys[n + 1], ( tools.numkeys - n - 1 ) * sizeof( dtkey_t ));
	tools.numkeys--;
	Con_Printf( "cam path key %i removed (%i left)\n", n, tools.numkeys );
}

static void DT_PathClear_f( void )
{
	tools.numkeys = 0;
	tools.path_play = false;
	Con_Printf( "cam path cleared\n" );
}

static void DT_PathList_f( void )
{
	for( int i = 0; i < tools.numkeys; i++ )
	{
		const dtkey_t *k = &tools.keys[i];

		Con_Printf( "%3i  t=%.2f  org %.0f %.0f %.0f  ang %.1f %.1f %.1f  fov %.1f\n", i, k->time,
			k->org[0], k->org[1], k->org[2], k->ang[0], k->ang[1], k->ang[2], k->fov );
	}

	Con_Printf( "%i keys\n", tools.numkeys );
}

/*
path_play        start the path
path_play seek   jump to the first key, then start
path_stop        back to the previous camera
*/
static void DT_PathPlay_f( void )
{
	if( !DT_CheckPlaying( ))
		return;

	if( !tools.numkeys )
	{
		Con_Printf( S_ERROR "the path has no keys\n" );
		return;
	}

	if( Cmd_Argc() > 1 && !Q_stricmp( Cmd_Argv( 1 ), "seek" ) && DT_CheckSeekable( ))
		DT_SeekTo( tools.keys[0].time );

	tools.path_play = true;
	Con_Printf( "cam path playing (%i keys, %.2f - %.2f)\n", tools.numkeys, tools.keys[0].time, tools.keys[tools.numkeys - 1].time );
}

static void DT_PathStop_f( void )
{
	tools.path_play = false;
	Con_Printf( "cam path stopped\n" );
}

static void DT_PathGoto_f( void )
{
	int	n;

	if( Cmd_Argc() < 2 )
	{
		Con_Printf( S_USAGE "path_goto <key>\n" );
		return;
	}

	n = Q_atoi( Cmd_Argv( 1 ));

	if( n < 0 || n >= tools.numkeys )
	{
		Con_Printf( S_ERROR "no such key\n" );
		return;
	}

	// jump the demo to the key time, the camera is placed by the path (path_play) or goes free
	if( DT_CheckSeekable( ))
		DT_SeekTo( tools.keys[n].time );

	DT_SetMode( DTCAM_FREE );
	VectorCopy( tools.keys[n].org, tools.org );
	VectorCopy( tools.keys[n].ang, tools.ang );
	tools.fov = tools.keys[n].fov;
}

static void DT_PathName( char *out, size_t size )
{
	Q_snprintf( out, size, "campath_%s.txt", Cmd_Argc() > 1 ? Cmd_Argv( 1 ) : "default" );
}

static void DT_PathSave_f( void )
{
	char	name[MAX_QPATH];
	file_t	*f;

	DT_PathName( name, sizeof( name ));

	if( !tools.numkeys )
	{
		Con_Printf( S_ERROR "the path has no keys\n" );
		return;
	}

	f = FS_Open( name, "w", true );

	if( !f )
	{
		Con_Printf( S_ERROR "couldn't write %s\n", name );
		return;
	}

	for( int i = 0; i < tools.numkeys; i++ )
	{
		const dtkey_t *k = &tools.keys[i];

		FS_Printf( f, "%f %f %f %f %f %f %f %f\n", k->time, k->org[0], k->org[1], k->org[2],
			k->ang[0], k->ang[1], k->ang[2], k->fov );
	}

	FS_Close( f );
	Con_Printf( "saved %i keys to %s\n", tools.numkeys, name );
}

static void DT_PathLoad_f( void )
{
	char	name[MAX_QPATH];
	fs_offset_t	len = 0;
	byte	*buf;
	const char *p;

	DT_PathName( name, sizeof( name ));
	buf = FS_LoadFile( name, &len, false );

	if( !buf )
	{
		Con_Printf( S_ERROR "couldn't read %s\n", name );
		return;
	}

	tools.numkeys = 0;
	p = (const char *)buf;

	while( tools.numkeys < DT_MAXKEYS )
	{
		dtkey_t	k;
		int	used = 0;

		if( sscanf( p, "%f %f %f %f %f %f %f %f%n", &k.time, &k.org[0], &k.org[1], &k.org[2],
			&k.ang[0], &k.ang[1], &k.ang[2], &k.fov, &used ) != 8 || used <= 0 )
			break;

		tools.keys[tools.numkeys++] = k;
		p += used;
	}

	Mem_Free( buf );
	Con_Printf( "loaded %i keys from %s\n", tools.numkeys, name );
}

/*
=================
DT_KeyDown

finds a key by its engine name once (keydefs.h is not included here)
=================
*/
static qboolean DT_KeyDown( int *cache, const char *name, const char *alt )
{
	if( *cache == 0 )
	{
		*cache = -1;

		// scan the engine key names once, no dependency on the key constants
		for( int k = 1; k < 256; k++ )
		{
			const char *kn = Key_KeynumToString( k );

			if( kn && ( !Q_stricmp( kn, name ) || ( alt && !Q_stricmp( kn, alt ))))
			{
				*cache = k;
				break;
			}
		}
	}

	return ( *cache > 0 ) ? Key_IsDown( *cache ) : false;
}

/*
=================
CL_DemoCameraOverride

called from cl_view.c (V_GetRefParams) with the view the demo wants to show.
returns true when the camera was replaced.
org / ang / fov are changed in place.
=================
*/
qboolean CL_DemoCameraOverride( vec3_t org, vec3_t ang, float *fov )
{
	qboolean	changed = false;
	float	frametime;
	vec3_t	tgt, pov_org, pov_ang;
	float	pov_fov;
	static int	k_space, k_ctrl, k_shift, k_alt;

	if( !cls.demoplayback || cls.state != ca_active )
	{
		tools.mode = DTCAM_POV;
		tools.path_play = false;
		tools.have_out = false;
		return false;
	}

	VectorCopy( org, pov_org );
	VectorCopy( ang, pov_ang );
	pov_fov = *fov;

	// real time, not demo time: the camera must keep working while the demo is paused or slowed down
	if( tools.lastframe != host.framecount )
	{
		double now = Platform_DoubleTime();

		frametime = bound( 0.0, now - tools.lasttime, 0.1 );
		tools.lasttime = now;
		tools.lastframe = host.framecount;

		// route scan: one sample per step, taken after the entities were updated for this frame
		if( tools.scan_active && !tools.scan_sampled )
		{
			vec3_t	spos;
			float	st = CL_DemoGetTime();

			if( DT_EntityOrigin( tools.scan_target, spos ) && tools.scan_count < DT_MAXSCAN )
			{
				tools.scan[tools.scan_count].time = st;
				VectorCopy( spos, tools.scan[tools.scan_count].org );
				tools.scan_count++;
			}

			if( st <= tools.scan_lasttime + 0.001f ) tools.scan_stuck++;
			else tools.scan_stuck = 0;

			tools.scan_lasttime = st;
			tools.scan_sampled = true;
		}

		if( tools.mode == DTCAM_FREE && cls.key_dest == key_game && !host.mouse_visible )
		{
			float	mx = 0.0f, my = 0.0f, speed;
			vec3_t	fwd, right, up, wish = { 0, 0, 0 };

			Platform_MouseMove( &mx, &my );

			if( mx == 0.0f && my == 0.0f )
			{
				// no relative mouse mode (Windows client dll without SDL): use the cursor position
				// and put the cursor back in the middle of the window every frame
				int	x = 0, y = 0, cx = refState.width / 2, cy = refState.height / 2;

				Platform_GetMousePos( &x, &y );

				if( tools.mouse_primed )
				{
					mx = x - cx;
					my = y - cy;
				}

				if( x != cx || y != cy )
					Platform_SetMousePos( cx, cy );

				tools.mouse_primed = true;
			}

			tools.ang[PITCH] = bound( -89.0f, tools.ang[PITCH] + my * m_pitch.value * demo_freesens.value, 89.0f );
			tools.ang[YAW] -= mx * m_yaw.value * demo_freesens.value;

			AngleVectors( tools.ang, fwd, right, up );

			if( Key_IsDown( 'w' )) VectorAdd( wish, fwd, wish );
			if( Key_IsDown( 's' )) VectorSubtract( wish, fwd, wish );
			if( Key_IsDown( 'd' )) VectorAdd( wish, right, wish );
			if( Key_IsDown( 'a' )) VectorSubtract( wish, right, wish );
			if( DT_KeyDown( &k_space, "space", NULL )) wish[2] += 1.0f;
			if( DT_KeyDown( &k_ctrl, "ctrl", "lctrl" )) wish[2] -= 1.0f;

			speed = demo_freespeed.value;
			if( DT_KeyDown( &k_shift, "shift", "lshift" )) speed *= 3.0f;
			if( DT_KeyDown( &k_alt, "alt", "lalt" )) speed *= 0.25f;

			if( VectorLength( wish ) > 1.0f )
				VectorNormalize( wish );

			VectorScale( wish, speed, wish );
			VectorLerp( tools.vel, DT_Blend( demo_freeaccel.value, frametime ), wish, tools.vel );
			VectorMA( tools.org, frametime, tools.vel, tools.org );
		}
		else if( tools.mode == DTCAM_TRIPOD && DT_EntityOrigin( DT_TargetIndex(), tgt ))
		{
			vec3_t aim, want;

			VectorCopy( tgt, aim );
			aim[2] += demo_camheight.value;
			DT_AimAngles( tools.org, aim, want );
			DT_SlerpAngles( tools.ang, want, DT_Blend( demo_camsmooth.value, frametime ), tools.ang );
		}
		else if(( tools.mode == DTCAM_THIRD || tools.mode == DTCAM_CHASE ) && DT_EntityOrigin( DT_TargetIndex(), tgt ))
		{
			vec3_t	fwd, base, want;
			int	idx = DT_TargetIndex();

			if( tools.mode == DTCAM_THIRD )
			{
				if( idx == cl.viewentity )
				{
					VectorCopy( pov_ang, want );
				}
				else
				{
					// player models store a third of the view pitch
					VectorCopy( clgame.entities[idx].angles, want );
					want[PITCH] = bound( -89.0f, -want[PITCH] * 3.0f, 89.0f );
				}

				VectorCopy( want, tools.ang );
			}
			else
			{
				// follow the direction the target is moving
				if( tools.chase_valid && frametime > 0.0001f )
				{
					float dx = tgt[0] - tools.chase_last[0], dy = tgt[1] - tools.chase_last[1];

					if(( dx * dx + dy * dy ) / ( frametime * frametime ) > 30.0f * 30.0f )
					{
						float yaw = RAD2DEG( atan2f( dy, dx ));
						tools.chase_yaw += DT_AngleDiff( yaw, tools.chase_yaw ) * DT_Blend( demo_camsmooth.value, frametime );
					}
				}
				else if( !tools.chase_valid )
				{
					tools.chase_yaw = pov_ang[YAW];
				}

				VectorCopy( tgt, tools.chase_last );
				tools.chase_valid = true;

				tools.ang[PITCH] = 15.0f;
				tools.ang[YAW] = tools.chase_yaw;
				tools.ang[ROLL] = 0.0f;
			}

			VectorCopy( tgt, base );
			base[2] += demo_camheight.value;
			AngleVectors( tools.ang, fwd, NULL, NULL );
			VectorMA( base, -demo_camdist.value, fwd, tools.org );
		}
	}

	// build the final view
	if( tools.mode != DTCAM_POV )
	{
		VectorCopy( tools.org, org );
		VectorCopy( tools.ang, ang );
		ang[ROLL] = demo_camroll.value;
		*fov = demo_camfov.value > 0.0f ? demo_camfov.value : pov_fov;
		changed = true;
	}

	if( tools.path_play && tools.numkeys > 0 )
	{
		float	pfov;

		DT_PathEval( CL_DemoGetTime(), org, ang, &pfov );
		*fov = pfov;
		changed = true;
	}

	VectorCopy( org, tools.out_org );
	VectorCopy( ang, tools.out_ang );
	tools.out_fov = *fov;
	tools.have_out = true;

	return changed;
}

/*
=================
helpers for the renderer hooks
=================
*/
/*
=================
CL_DemoForceThirdPerson

the engine asks CL_IsThirdPerson() to decide whether the local player model is drawn.
true for every outside camera, so the model shows without the "thirdperson" command
=================
*/
qboolean CL_DemoForceThirdPerson( void )
{
	return cls.demoplayback && ( tools.mode != DTCAM_POV || tools.path_play );
}

qboolean CL_DemoHideHUD( void )
{
	return cls.demoplayback && demo_hidehud.value;
}

qboolean CL_DemoHideViewModel( void )
{
	return cls.demoplayback && ( demo_hideviewmodel.value || tools.mode != DTCAM_POV || tools.path_play );
}

/*
=================
CL_DemoDraw3D

draws the camera path, key cameras and the target trail.
call it where the renderer draws client transparent triangles (3D mode, view already set up).
=================
*/
static void DT_Line( const vec3_t a, const vec3_t b )
{
	ref.dllFuncs.Vertex3f( a[0], a[1], a[2] );
	ref.dllFuncs.Vertex3f( b[0], b[1], b[2] );
}

void CL_DemoDraw3D( void )
{
	float	t;
	int	near_key = -1;

	if( !cls.demoplayback || demo_hidehud.value )
		return;

	if( !( demo_pathshow.value && tools.numkeys > 0 ) && !( demo_trail.value && tools.trail_count > 1 )
		&& !( demo_route.value && tools.scan_count > 1 && !tools.scan_active ))
		return;

	t = CL_DemoGetTime();

	ref.dllFuncs.TriRenderMode( kRenderTransAdd );
	ref.dllFuncs.GL_Bind( XASH_TEXTURE0, R_GetBuiltinTexture( REF_WHITE_TEXTURE ));

	// camera path
	if( demo_pathshow.value && tools.numkeys > 0 )
	{
		float	best = 1e9f;

		for( int i = 0; i < tools.numkeys; i++ )
		{
			if( fabsf( tools.keys[i].time - t ) < best )
			{
				best = fabsf( tools.keys[i].time - t );
				near_key = i;
			}
		}

		if( tools.numkeys > 1 )
		{
			float t0 = tools.keys[0].time, t1 = tools.keys[tools.numkeys - 1].time;
			float step = Q_max(( t1 - t0 ) / 300.0f, 0.01f );
			vec3_t prev, cur, a;
			float f;

			ref.dllFuncs.Color4f( 0.0f, 1.0f, 1.0f, 1.0f );
			ref.dllFuncs.Begin( TRI_LINES );
			DT_PathEval( t0, prev, a, &f );

			for( float s = t0 + step; s < t1 + step; s += step )
			{
				DT_PathEval( Q_min( s, t1 ), cur, a, &f );
				DT_Line( prev, cur );
				VectorCopy( cur, prev );
			}

			ref.dllFuncs.End();
		}

		// key cameras as small pyramids
		for( int i = 0; i < tools.numkeys; i++ )
		{
			const dtkey_t *k = &tools.keys[i];
			vec3_t fwd, right, up, c[4], tip;

			AngleVectors( k->ang, fwd, right, up );
			VectorCopy( k->org, tip );

			for( int j = 0; j < 4; j++ )
			{
				float sx = ( j & 1 ) ? 12.0f : -12.0f, sy = ( j & 2 ) ? 8.0f : -8.0f;

				VectorMA( tip, 24.0f, fwd, c[j] );
				VectorMA( c[j], sx, right, c[j] );
				VectorMA( c[j], sy, up, c[j] );
			}

			if( i == near_key ) ref.dllFuncs.Color4f( 1.0f, 1.0f, 0.0f, 1.0f );
			else ref.dllFuncs.Color4f( 0.0f, 0.8f, 1.0f, 1.0f );

			ref.dllFuncs.Begin( TRI_LINES );
			for( int j = 0; j < 4; j++ ) DT_Line( tip, c[j] );
			DT_Line( c[0], c[1] );
			DT_Line( c[1], c[3] );
			DT_Line( c[3], c[2] );
			DT_Line( c[2], c[0] );
			ref.dllFuncs.End();
		}
	}

	// target trail
	if( demo_trail.value && tools.trail_count > 1 )
	{
		float maxage = demo_traillen.value;

		ref.dllFuncs.Color4f( 0.2f, 1.0f, 0.2f, 1.0f );
		ref.dllFuncs.Begin( TRI_LINES );

		for( int i = 1; i < tools.trail_count; i++ )
		{
			const dttrail_t *a = &tools.trail[( tools.trail_head - tools.trail_count + i - 1 + DT_MAXTRAIL ) % DT_MAXTRAIL];
			const dttrail_t *b = &tools.trail[( tools.trail_head - tools.trail_count + i + DT_MAXTRAIL ) % DT_MAXTRAIL];

			if( maxage > 0.0f && t - b->time > maxage )
				continue;

			DT_Line( a->org, b->org );
		}

		ref.dllFuncs.End();
	}

	// whole scanned route: green = already played, orange = still to come
	if( demo_route.value && tools.scan_count > 1 && !tools.scan_active )
	{
		ref.dllFuncs.Begin( TRI_LINES );

		for( int i = 1; i < tools.scan_count; i++ )
		{
			const dttrail_t *a = &tools.scan[i - 1], *b = &tools.scan[i];

			if( b->time <= t ) ref.dllFuncs.Color4f( 0.2f, 1.0f, 0.2f, 1.0f );
			else ref.dllFuncs.Color4f( 1.0f, 0.6f, 0.1f, 1.0f );

			DT_Line( a->org, b->org );
		}

		ref.dllFuncs.End();
	}

	ref.dllFuncs.Color4f( 1.0f, 1.0f, 1.0f, 1.0f );
	ref.dllFuncs.TriRenderMode( kRenderNormal );
}

/*
=================
panel helpers: cvars the demo panel may read, set and toggle by name
=================
*/
static convar_t *const dt_panelcvars[] =
{
	&demo_entmode, &demo_radius, &demo_trail, &demo_route, &demo_pathshow, &demo_hidehud, &demo_hideviewmodel, &demo_ui_nopause,
	&demo_freespeed, &demo_freeaccel, &demo_freesens, &demo_camfov, &demo_camroll, &demo_camdist,
	&demo_camheight, &demo_camsmooth, &demo_traillen,
};

static convar_t *DT_FindPanelCvar( const char *name )
{
	for( int i = 0; i < (int)( sizeof( dt_panelcvars ) / sizeof( dt_panelcvars[0] )); i++ )
	{
		if( !Q_stricmp( dt_panelcvars[i]->name, name ))
			return dt_panelcvars[i];
	}

	// renderer cvars (gl_demofx.c) and the wireframe switch live in the renderer
	if( !Q_strnicmp( name, "r_demo_", 7 ) || !Q_stricmp( name, "gl_wireframe" ))
		return Cvar_FindVar( name );

	return NULL;
}

qboolean CL_DemoCvarIs( const char *name, const char *value )
{
	convar_t *cv = DT_FindPanelCvar( name );

	return cv && cv->string && !Q_strcmp( cv->string, value );
}

float CL_DemoCvarGet( const char *name )
{
	convar_t *cv = DT_FindPanelCvar( name );

	return cv ? cv->value : 0.0f;
}

void CL_DemoCvarSet( const char *name, float value )
{
	convar_t *cv = DT_FindPanelCvar( name );

	if( cv ) Cvar_DirectSetValue( cv, value );
}

/*
demo_toggle <cvar>   flips one of the demo switches and tells you the new value
*/
static void DT_Toggle_f( void )
{
	convar_t *cv;

	if( Cmd_Argc() >= 2 && !Q_strnicmp( Cmd_Argv( 1 ), "r_demo_", 7 ) && !DT_FindPanelCvar( Cmd_Argv( 1 )))
	{
		Con_Printf( S_ERROR "%s doesn't exist: the renderer in use is not the new ref_gl.dll (copy build\\ref\\gl\\ref_gl.dll next to xash.dll)\n", Cmd_Argv( 1 ));
		return;
	}

	if( Cmd_Argc() < 2 || !( cv = DT_FindPanelCvar( Cmd_Argv( 1 ))))
	{
		Con_Printf( S_USAGE "demo_toggle <demo_trail|demo_route|demo_pathshow|r_demo_noworld|gl_wireframe|demo_hidehud|demo_hideviewmodel|demo_ui_nopause>\n" );
		return;
	}

	Cvar_DirectSetValue( cv, cv->value != 0.0f ? 0.0f : 1.0f );
	Con_Printf( "%s %s\n", cv->name, cv->value != 0.0f ? "ON" : "off" );
}

/*
=================
CL_DemoPanelState

everything the console's demo panel needs to draw itself
=================
*/
qboolean CL_DemoPanelState( demopanel_state_t *st )
{
	if( !cls.demoplayback || cls.state != ca_active )
		return false;

	st->mode = tools.mode;
	st->target = DT_TargetIndex();
	st->numkeys = tools.numkeys;
	st->scan_count = tools.scan_count;
	st->paused = tools.seek_active ? tools.seek_repause : ( cl.paused != 0 );
	st->loop = tools.loop;
	st->path_play = tools.path_play;
	st->scan_busy = tools.scan_active || tools.scan_pending;
	st->seeking = tools.seek_active;
	st->time = CL_DemoGetTime();
	st->length = CL_DemoGetLength();
	st->loop_a = tools.loop_a;
	st->loop_b = tools.loop_b;
	st->speed = sys_timescale.value;

	return true;
}

/*
=================
demo_set <cvar> <value>   set one of the demo / render cvars and tell what happened
demo_fxreset              back to the normal picture and normal players
demo_ents <0-5>           entity filter
=================
*/
static void DT_Set_f( void )
{
	convar_t *cv;

	if( Cmd_Argc() >= 3 && !Q_strnicmp( Cmd_Argv( 1 ), "r_demo_", 7 ) && !DT_FindPanelCvar( Cmd_Argv( 1 )))
	{
		Con_Printf( S_ERROR "%s doesn't exist: the renderer in use is not the new ref_gl.dll (copy build\\ref\\gl\\ref_gl.dll next to xash.dll)\n", Cmd_Argv( 1 ));
		return;
	}

	if( Cmd_Argc() < 3 || !( cv = DT_FindPanelCvar( Cmd_Argv( 1 ))))
	{
		Con_Printf( S_USAGE "demo_set <demo_* | r_demo_* | gl_wireframe> <value>\n" );
		return;
	}

	Cvar_DirectSet( cv, Cmd_Argv( 2 ));
	Con_Printf( "%s = %s\n", cv->name, cv->string );
}

static void DT_FxReset_f( void )
{
	static const char *const defaults[][2] =
	{
		{ "r_demo_bright", "0" }, { "r_demo_contrast", "1" }, { "r_demo_sat", "1" }, { "r_demo_tint", "255 255 255" },
		{ "r_demo_depthview", "0" }, { "r_demo_dof", "0" }, { "r_demo_mblur", "0" }, { "r_demo_clip", "0" },
		{ "r_demo_pmode", "0" }, { "r_demo_pmaterial", "0" }, { "r_demo_pthrough", "0" }, { "r_demo_pglow", "0" },
		{ "r_demo_poutline", "0" }, { "gl_wireframe", "0" }, { "demo_entmode", "0" }, { "r_demo_noworld", "0" },
	};

	for( int i = 0; i < (int)( sizeof( defaults ) / sizeof( defaults[0] )); i++ )
	{
		convar_t *cv = DT_FindPanelCvar( defaults[i][0] );

		if( cv ) Cvar_DirectSet( cv, defaults[i][1] );
	}

	Con_Printf( "render effects, player looks and entity filter reset\n" );
}

static void DT_Ents_f( void )
{
	static const char *const names[] =
	{
		"all entities", "players only", "selected player only", "everything within the radius of the target",
		"players + everything within the radius", "no entities (map only)",
	};
	int mode;

	if( Cmd_Argc() < 2 )
	{
		Con_Printf( S_USAGE "demo_ents <0-5>   (now %i: %s)\n", (int)demo_entmode.value, names[bound( 0, (int)demo_entmode.value, 5 )] );
		return;
	}

	mode = bound( 0, Q_atoi( Cmd_Argv( 1 )), 5 );
	Cvar_DirectSetValue( &demo_entmode, mode );
	Con_Printf( "entities: %s%s\n", names[mode], ( mode == 3 || mode == 4 ) ? va( " (radius %g, target %i)", demo_radius.value, DT_TargetIndex( )) : "" );
}

/*
=================
CL_DemoEntityAllowed

called for every entity before it goes into the draw list
=================
*/
qboolean CL_DemoEntityAllowed( cl_entity_t *ent )
{
	int	mode = (int)demo_entmode.value;
	int	target;
	qboolean	isplayer;
	vec3_t	tgt, pos;
	float	r;

	if( mode == 0 )
		return true;

	isplayer = ent->player || ( ent->index >= 1 && ent->index <= cl.maxclients );
	target = DT_TargetIndex();

	switch( mode )
	{
	case 1: return isplayer;
	case 2: return isplayer && ent->index == target;
	case 5: return false;
	}

	// 3: everything within the radius, 4: players always, the rest within the radius
	if( ent->index == target )
		return true;

	if( mode == 4 && isplayer )
		return true;

	if( !DT_EntityOrigin( target, tgt ))
		return true;

	VectorCopy( ent->origin, pos );

	// brush entities have their origin at 0 0 0, use the middle of the model
	if( ent->model && ent->model->type == mod_brush )
	{
		for( int i = 0; i < 3; i++ )
			pos[i] += ( ent->model->mins[i] + ent->model->maxs[i] ) * 0.5f;
	}

	r = Q_max( 16.0f, demo_radius.value );

	return DT_DistSq( pos, tgt ) <= r * r;
}

/*
=================
CL_DemoRefreshEntities

while paused the draw list isn't rebuilt. true once after a filter setting changed
=================
*/
qboolean CL_DemoRefreshEntities( void )
{
	static int	lastmode = -1, lasttarget = -1;
	static float	lastradius = -1.0f;
	int	mode = (int)demo_entmode.value, target = DT_TargetIndex();

	if( !cls.demoplayback )
		return false;

	if( mode == lastmode && target == lasttarget && demo_radius.value == lastradius )
		return false;

	lastmode = mode;
	lasttarget = target;
	lastradius = demo_radius.value;

	return true;
}

static void DT_Clean_f( void )
{
	float	v;

	if( Cmd_Argc() > 1 ) v = Q_atoi( Cmd_Argv( 1 )) ? 1.0f : 0.0f;
	else v = ( demo_hidehud.value || demo_hideviewmodel.value ) ? 0.0f : 1.0f;

	Cvar_DirectSetValue( &demo_hidehud, v );
	Cvar_DirectSetValue( &demo_hideviewmodel, v );
	Con_Printf( "clean feed %s (HUD and viewmodel)\n", v != 0.0f ? "ON" : "off" );
}

/*
=================
CL_DemoInit

register cvars and commands (called from CL_InitLocal)
=================
*/
void CL_DemoInit( void )
{
	Cvar_RegisterVariable( &demo_time );
	Cvar_RegisterVariable( &demo_length );
	Cvar_RegisterVariable( &demo_paused );
	Cvar_RegisterVariable( &demo_ui_nopause );
	Cvar_RegisterVariable( &demo_freespeed );
	Cvar_RegisterVariable( &demo_freeaccel );
	Cvar_RegisterVariable( &demo_freesens );
	Cvar_RegisterVariable( &demo_camfov );
	Cvar_RegisterVariable( &demo_camroll );
	Cvar_RegisterVariable( &demo_camdist );
	Cvar_RegisterVariable( &demo_camheight );
	Cvar_RegisterVariable( &demo_camsmooth );
	Cvar_RegisterVariable( &demo_entmode );
	Cvar_RegisterVariable( &demo_radius );
	Cvar_RegisterVariable( &demo_hidehud );
	Cvar_RegisterVariable( &demo_hideviewmodel );
	Cvar_RegisterVariable( &demo_pathshow );
	Cvar_RegisterVariable( &demo_trail );
	Cvar_RegisterVariable( &demo_traillen );
	Cvar_RegisterVariable( &demo_route );

	Cmd_AddCommand( "demo_pause", DT_Pause_f, "pause or resume the demo [0|1]" );
	Cmd_AddCommand( "demo_step", DT_Step_f, "advance a paused demo by <n> frames" );
	Cmd_AddCommand( "demo_skip", DT_Skip_f, "jump <seconds> forward or back (back reloads the demo)" );
	Cmd_AddCommand( "demo_seek", DT_Seek_f, "jump to an absolute time in seconds" );
	Cmd_AddCommand( "demo_speed", DT_Speed_f, "playback speed 0.05 - 8" );
	Cmd_AddCommand( "demo_loop", DT_Loop_f, "demo_loop <a> <b> | a | b | off | (toggle)" );
	Cmd_AddCommand( "demo_scan", DT_Scan_f, "read the whole route of the target ahead of time [cancel]" );
	Cmd_AddCommand( "demo_info", DT_Info_f, "print the demo tools state" );
	Cmd_AddCommand( "demo_set", DT_Set_f, "set a demo / render cvar: demo_set <cvar> <value>" );
	Cmd_AddCommand( "demo_fxreset", DT_FxReset_f, "reset render effects, player looks and the entity filter" );
	Cmd_AddCommand( "demo_ents", DT_Ents_f, "entity filter 0 all, 1 players, 2 selected, 3 radius, 4 players + radius, 5 none" );
	Cmd_AddCommand( "demo_toggle", DT_Toggle_f, "flip a demo switch (demo_trail, demo_route, demo_hidehud...)" );
	Cmd_AddCommand( "demo_clean", DT_Clean_f, "hide HUD and viewmodel [0|1]" );

	Cmd_AddCommand( "demo_pov", DT_Pov_f, "back to the recorded view" );
	Cmd_AddCommand( "demo_free", DT_Free_f, "toggle the free camera" );
	Cmd_AddCommand( "demo_tripod", DT_Tripod_f, "toggle the tripod camera (fixed spot, looks at the target)" );
	Cmd_AddCommand( "demo_third", DT_Third_f, "third person behind the target [distance]" );
	Cmd_AddCommand( "demo_chase", DT_Chase_f, "chase camera behind the target's movement [distance]" );
	Cmd_AddCommand( "demo_target", DT_Target_f, "me | next | prev | <entity>" );

	Cmd_AddCommand( "path_add", DT_PathAdd_f, "add a camera key at the current demo time [time]" );
	Cmd_AddCommand( "path_remove", DT_PathRemove_f, "remove a key [n] (default: nearest to now)" );
	Cmd_AddCommand( "path_clear", DT_PathClear_f, "remove all keys" );
	Cmd_AddCommand( "path_list", DT_PathList_f, "list the keys" );
	Cmd_AddCommand( "path_play", DT_PathPlay_f, "play the camera path [seek]" );
	Cmd_AddCommand( "path_stop", DT_PathStop_f, "stop the camera path" );
	Cmd_AddCommand( "path_goto", DT_PathGoto_f, "jump to key <n>" );
	Cmd_AddCommand( "path_save", DT_PathSave_f, "save keys to campath_<name>.txt" );
	Cmd_AddCommand( "path_load", DT_PathLoad_f, "load keys from campath_<name>.txt" );
}

/*
=================
CL_DemoFrame

called every frame from CL_ReadPackets, right after the demo messages were read
=================
*/
void CL_DemoFrame( void )
{
	float	t;

	if( dt_keepconsole && cls.key_dest != key_console )
		Key_SetKeyDest( key_console );

	if( !cls.demoplayback )
	{
		tools.stepframes = 0;
		tools.mode = DTCAM_POV;
		tools.path_play = false;
		tools.scan_active = false;

		// a rewind restarts the demo, so a short gap is normal, but not forever
		if( tools.seek_active && !tools.seek_restarting )
			DT_SeekCancel();
		else if( tools.seek_active && host.realtime > tools.seek_expire )
			DT_SeekCancel();

		if( demo_time.value != 0.0f ) Cvar_DirectSetValue( &demo_time, 0.0f );
		if( demo_length.value != 0.0f ) Cvar_DirectSetValue( &demo_length, 0.0f );
		if( demo_paused.value != 0.0f ) Cvar_DirectSetValue( &demo_paused, 0.0f );
		return;
	}

	DT_SeekFrame();

	// route scan: push the clock forward a little each frame
	if( tools.scan_active && tools.scan_sampled )
	{
		float len = CL_DemoGetLength();
		float now = CL_DemoGetTime();

		tools.scan_sampled = false;
		S_StopAllSounds( true );
		CL_ClearEffects();

		if( now >= len - 0.6f || tools.scan_stuck > 120 || tools.scan_count >= DT_MAXSCAN )
		{
			tools.scan_active = false;
			Con_Printf( "route scanned: %i points over %.1f seconds, going back\n", tools.scan_count, now );
			DT_SeekTo( tools.scan_return );
			tools.seek_repause = tools.scan_repause;
		}
		else
		{
			demo.starttime -= tools.scan_step;
			cl.paused = false;
		}
	}

	// frame stepping: pause again once the requested frames have run
	if( tools.stepframes > 0 && --tools.stepframes == 0 )
		cl.paused = true;

	t = CL_DemoGetTime();

	// A-B loop (a backward jump reloads the demo)
	if( tools.loop && !tools.seek_active && !tools.scan_active && !cl.paused && cls.demoplayback == DEMO_XASH3D && t >= tools.loop_b )
		DT_SeekTo( tools.loop_a );

	// trail of the target
	if( !cl.paused && !tools.seek_active && !tools.scan_active )
	{
		vec3_t	pos;
		int	idx = DT_TargetIndex();

		if( idx != tools.trail_target )
		{
			tools.trail_target = idx;
			DT_ClearTrail();
		}

		if( DT_EntityOrigin( idx, pos ))
		{
			if( tools.trail_count > 0 )
			{
				const dttrail_t *last = &tools.trail[( tools.trail_head - 1 + DT_MAXTRAIL ) % DT_MAXTRAIL];

				if( t < last->time ) DT_ClearTrail(); // time went backwards
			}

			if( tools.trail_count == 0 || DT_DistSq( pos, tools.trail[( tools.trail_head - 1 + DT_MAXTRAIL ) % DT_MAXTRAIL].org ) > 4.0f )
			{
				tools.trail[tools.trail_head].time = t;
				VectorCopy( pos, tools.trail[tools.trail_head].org );
				tools.trail_head = ( tools.trail_head + 1 ) % DT_MAXTRAIL;
				tools.trail_count = Q_min( tools.trail_count + 1, DT_MAXTRAIL );
			}
		}
	}

	// the renderer's world clip box follows the target
	if( CL_DemoCvarGet( "r_demo_clip" ) != 0.0f )
	{
		vec3_t	c;

		if( DT_EntityOrigin( DT_TargetIndex(), c ))
		{
			CL_DemoCvarSet( "r_demo_clip_x", c[0] );
			CL_DemoCvarSet( "r_demo_clip_y", c[1] );
			CL_DemoCvarSet( "r_demo_clip_z", c[2] );
		}
	}

	// readouts
	if( cls.demoplayback == DEMO_XASH3D && demo.directory.entries )
	{
		float len = CL_DemoGetLength();

		if( fabsf( demo_time.value - t ) > 0.001f ) Cvar_DirectSetValue( &demo_time, t );
		if( fabsf( demo_length.value - len ) > 0.01f ) Cvar_DirectSetValue( &demo_length, len );
	}

	if(( demo_paused.value != 0.0f ) != ( cl.paused != 0 ))
		Cvar_DirectSetValue( &demo_paused, cl.paused ? 1.0f : 0.0f );
}
