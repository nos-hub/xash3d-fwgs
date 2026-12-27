/*
console.c - developer console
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
#include "keydefs.h"
#include "protocol.h"		// get the protocol version
#include "con_nprint.h"
#include "qfont.h"
#include "wadfile.h"
#include "input.h"
#include "utflib.h"

static CVAR_DEFINE_AUTO( scr_conspeed, "600", FCVAR_ARCHIVE, "console moving speed" );
static CVAR_DEFINE_AUTO( con_notifytime, "3", FCVAR_ARCHIVE, "notify time to live" );
CVAR_DEFINE_AUTO( con_fontsize, "1", FCVAR_ARCHIVE, "console font number (0, 1 or 2)" );
static CVAR_DEFINE_AUTO( con_fontrender, "2", FCVAR_ARCHIVE, "console font render mode (0: additive, 1: holes, 2: trans)" );
static CVAR_DEFINE_AUTO( con_charset, "cp1251", FCVAR_ARCHIVE, "console font charset (only cp1251 supported now)" );
static CVAR_DEFINE_AUTO( con_fontscale, "1.0", FCVAR_ARCHIVE, "scale font texture" );
static CVAR_DEFINE_AUTO( con_fontnum, "-1", FCVAR_ARCHIVE, "console font number (0, 1 or 2), -1 for autoselect" );
static CVAR_DEFINE_AUTO( con_color, "240 180 24", FCVAR_ARCHIVE, "set a custom console color" );
static CVAR_DEFINE_AUTO( scr_drawversion, "1", FCVAR_ARCHIVE, "draw version in menu or screenshots, doesn't affect console" );
static CVAR_DEFINE_AUTO( con_oldfont, "0", 0, "use legacy font from gfx.wad, might be missing or broken" );
static CVAR_DEFINE_AUTO( con_showcompletion, "1", FCVAR_ARCHIVE, "perform simplified autocompletion while typing" );

// SourceSurge panel console
static CVAR_DEFINE_AUTO( con_style, "1", FCVAR_ARCHIVE, "console style (0: classic slide-down, 1: floating resizable panel)" );
static CVAR_DEFINE_AUTO( con_px, "0.06", FCVAR_ARCHIVE, "panel console left edge, fraction of screen width" );
static CVAR_DEFINE_AUTO( con_py, "0.05", FCVAR_ARCHIVE, "panel console top edge, fraction of screen height" );
static CVAR_DEFINE_AUTO( con_pw, "0.88", FCVAR_ARCHIVE, "panel console width, fraction of screen width" );
static CVAR_DEFINE_AUTO( con_ph, "0.62", FCVAR_ARCHIVE, "panel console height, fraction of screen height" );
static CVAR_DEFINE_AUTO( con_bgcolor, "16 18 24", FCVAR_ARCHIVE, "panel console background color (r g b)" );
static CVAR_DEFINE_AUTO( con_bgalpha, "0.94", FCVAR_ARCHIVE, "panel console background opacity (0..1)" );
static CVAR_DEFINE_AUTO( con_bgimage, "", FCVAR_ARCHIVE, "panel console background image path (empty to disable)" );
static CVAR_DEFINE_AUTO( con_bgimagealpha, "0.25", FCVAR_ARCHIVE, "panel console background image opacity (0..1)" );
static CVAR_DEFINE_AUTO( con_accent, "86 156 255", FCVAR_ARCHIVE, "panel console accent color (r g b)" );
static CVAR_DEFINE_AUTO( con_color_info, "214 219 228", FCVAR_ARCHIVE, "panel console normal text color (r g b)" );
static CVAR_DEFINE_AUTO( con_color_warn, "255 204 77", FCVAR_ARCHIVE, "panel console warning text color (r g b)" );
static CVAR_DEFINE_AUTO( con_color_error, "255 99 99", FCVAR_ARCHIVE, "panel console error text color (r g b)" );
static CVAR_DEFINE_AUTO( con_color_cmd, "112 196 255", FCVAR_ARCHIVE, "panel console command echo color (r g b)" );

static int g_codepage = 0;

static qboolean g_messagemode_privileged = true;

#define CON_TIMES		4	// notify lines
#define CON_MAX_TIMES	64	// notify max lines
#define COLOR_DEFAULT	'7'
#define CON_HISTORY		64
#define MAX_DBG_NOTIFY	128
#if XASH_LOW_MEMORY
#define CON_NUMFONTS	1		// do not load different font textures
#define CON_TEXTSIZE	32768	// max scrollback buffer characters in console (32 kb)
#define CON_MAXLINES	2048	// max scrollback buffer lines in console
#else
#define CON_NUMFONTS	3	// maxfonts
#define CON_TEXTSIZE	1048576	// max scrollback buffer characters in console (1 Mb)
#define CON_MAXLINES	16384	// max scrollback buffer lines in console
#endif
#define CON_LINES( i )	(con.lines[(con.lines_first + (i)) % con.maxlines])
#define CON_LINES_COUNT	con.lines_count
#define CON_LINES_LAST()	CON_LINES( CON_LINES_COUNT - 1 )

// console color typeing
rgba_t g_color_table[8] =
{
{   0,   0,   0, 255 },	// black
{ 255,   0,   0, 255 },	// red
{   0, 255,   0, 255 },	// green
{ 255, 255,   0, 255 },	// yellow
{   0,   0, 255, 255 },	// blue
{   0, 255, 255, 255 },	// cyan
{ 255,   0, 255, 255 },	// magenta
{ 240, 180,  24, 255 },	// default color (can be changed by user)
};

enum
{
	CON_BUTTON_SELECT_ALL,
	CON_BUTTON_COPY,
	CON_BUTTON_PASTE,
	CON_BUTTON_LEGACY_COUNT,	// classic console only has the buttons above
	CON_BUTTON_CLEAR = CON_BUTTON_LEGACY_COUNT,
	CON_BUTTON_LVL_INFO,
	CON_BUTTON_LVL_WARN,
	CON_BUTTON_LVL_ERROR,
	CON_BUTTON_COUNT
};

static const char *const con_buttons[CON_BUTTON_COUNT] =
{
	"Select all",
	"Copy",
	"Paste",
	"Clear",
	"Info",
	"Warn",
	"Error",
};

// log levels, used for coloring and filtering
enum
{
	CON_LVL_INFO,
	CON_LVL_WARN,
	CON_LVL_ERROR,
	CON_LVL_CMD,
	CON_LVL_COUNT
};

#define CON_LVLMASK_ALL	7	// info | warn | error

typedef struct
{
	string		szNotify;
	float		expire;
	rgba_t		color;
	int		key_dest;
} notify_t;

typedef struct con_lineinfo_s
{
	char		*start;
	size_t		length;
	double		addtime;		// notify stuff
	qboolean	wrapped;		// line was cut at console width, text continues on the next line
	int        level;        // CON_LVL_*
} con_lineinfo_t;

#define CON_MAXSUGG	256
#define CON_SUGGROWS	10

typedef struct
{
	char     name[64];
	char     info[96];
	qboolean cvar;
} con_sugg_t;

typedef struct
{
	wrect_t panel, title, toolbar, filter, log, input;
	int     input_x;
} con_layout_t;

typedef struct history_line_s
{
	string buffer;
	int    cursor;
	int    scroll;
} history_line_t;

typedef struct con_history_s
{
	history_line_t lines[CON_HISTORY];
	history_line_t backup;
	int     line; // the line being displayed from history buffer will be <= nextHistoryLine
	int     next; // the last line in the history buffer, not masked
} con_history_t;

typedef struct
{
	qboolean		initialized;

	// conbuffer
	char		*buffer;		// common buffer for all console lines
	int		bufsize;		// CON_TEXSIZE
	con_lineinfo_t	*lines;		// console lines
	int		maxlines;		// CON_MAXLINES

	int		lines_first;	// cyclic buffer
	int		lines_count;
	int		num_times;	// overlay lines count

	// console scroll
	int		backscroll;	// lines up from bottom to display
	int 		linewidth;	// characters across screen

	// console animation
	float		showlines;	// how many lines we should display
	float		vislines;		// in scanlines

	// console images
	int		background;	// console background

	// console fonts
	cl_font_t		chars[CON_NUMFONTS];// fonts.wad/font1.fnt
	cl_font_t		*curFont;

	// console input
	field_t		input;
	field_t		input_completion;

	// chatfiled
	field_t		chat;
	string		chat_cmd;		// can be overrieded by user

	// console history
	con_history_t	history;
	qboolean		historyLoaded;

	notify_t		notify[MAX_DBG_NOTIFY]; // for Con_NXPrintf
	qboolean		draw_notify;	// true if we have NXPrint message

	// scrollback text selection, lines are counted from lines_first
	struct
	{
		int      anchor_line, anchor_offset;
		int      caret_line, caret_offset;
		qboolean dragging;
	} sel;

	// scrollback layout from the last frame, for mouse hit testing
	int draw_firstline;
	int draw_lastline; // -1 if nothing was drawn
	int draw_x;
	int draw_y; // top of the last line

	wrect_t buttons[CON_BUTTON_COUNT];
	int mouse_x, mouse_y;

	// panel console
	field_t      filter;
	qboolean     filter_focus;
	int          levelmask;
	int          bgimage;
	qboolean     bgimage_dirty;
	rgba_t       bgcolor, accent;
	rgba_t       lvlcolor[CON_LVL_COUNT];
	con_layout_t lay;
	wrect_t      sugg_box;
	int          sugg_first, sugg_rows, sugg_rowh;

	struct
	{
		int     mode;
		int     mx, my;
		wrect_t start;
	} drag;
} console_t;

static console_t		con;

static void Con_ClearField( field_t *edit );
static void Field_CharEvent( field_t *edit, int ch );
static void Con_InvalidateFonts( void );

static void Con_LoadHistory( con_history_t *self );
static void Con_SaveHistory( con_history_t *self );

static con_sugg_t con_sugg[CON_MAXSUGG];
static int con_sugg_count = 0;
static int con_sugg_sel = -1;

static void Con_PanelRect( wrect_t *r );
static void Con_ComputeLayout( int yoff );
static qboolean Con_PanelKey( int key );
static void Con_MouseClickPanel( void );
static void Con_DragUpdate( int x, int y );
static void Con_UpdateSuggestions( void );
static void Con_UpdateStyleCvars( qboolean force );
static qboolean Con_DemoPanelClick( int x, int y );
static void Con_DemoPanelDrag( int x, int y );
static void Con_DrawDemoPanel( void );
static void Con_ClearBg_f( void );

static qboolean Con_NewStyle( void )
{
	return con_style.value != 0.0f;
}

static void Con_Fill( int x, int y, int w, int h, const byte *c, int a )
{
	if( w <= 0 || h <= 0 ) return;
	ref.dllFuncs.FillRGBA( kRenderTransTexture, x, y, w, h, c[0], c[1], c[2], bound( 0, a, 255 ));
}

static int Con_ClassifyLine( const char *s )
{
	while( *s == '\1' || *s == '\2' || *s == '\3' ) s++;
	while( IsColorString( s )) s += 2;

	if( *s == '>' )
		return CON_LVL_CMD;

	if( !Q_strnicmp( s, "error", 5 ) || !Q_strnicmp( s, "host_error", 10 ) || !Q_strnicmp( s, "sys_error", 9 ) ||
		!Q_strnicmp( s, "fatal", 5 ) || !Q_strnicmp( s, "couldn't", 8 ) || !Q_strnicmp( s, "can't", 5 ) ||
		!Q_strnicmp( s, "cannot", 6 ) || !Q_strnicmp( s, "failed", 6 ))
		return CON_LVL_ERROR;

	if( !Q_strnicmp( s, "warning", 7 ) || !Q_strnicmp( s, "warn", 4 ))
		return CON_LVL_WARN;

	return CON_LVL_INFO;
}

static qboolean Con_LineVisible( const con_lineinfo_t *li )
{
	int bit;

	if( !li || !li->start || li->start[0] == '\1' )
		return false; // notify-only line

	if( !Con_NewStyle( ))
		return true;

	switch( li->level )
	{
	case CON_LVL_WARN:  bit = 2; break;
	case CON_LVL_ERROR: bit = 4; break;
	default:            bit = 1; break;
	}

	if( !FBitSet( con.levelmask, bit ))
		return false;

	if( con.filter.buffer[0] && !Q_stristr( li->start, con.filter.buffer ))
		return false;

	return true;
}

static qboolean Con_HasSelection( void )
{
	return con.sel.anchor_line != con.sel.caret_line || con.sel.anchor_offset != con.sel.caret_offset;
}

static void Con_ClearSelection( void )
{
	memset( &con.sel, 0, sizeof( con.sel ));
}

/*
================
Con_BackgroundMapActive
================
*/
static qboolean Con_BackgroundMapActive( void )
{
	return sv_background.value != 0.0f || cl.background;
}

/*
================
Con_Clear_f
================
*/
static void Con_Clear_f( void )
{
	con.lines_count = 0;
	con.backscroll = 0; // go to end
	Con_ClearSelection();
}

/*
================
Con_SetColor
================
*/
static void Con_SetColor( void )
{
	if( Con_NewStyle( ))
		return; // the panel console uses con_color_info

	if( !FBitSet( con_color.flags, FCVAR_CHANGED ))
		return;

	int r, g, b;
	int num = sscanf( con_color.string, "%i %i %i", &r, &g, &b );

	switch( num )
	{
	case 1:
		Con_DefaultColor( r, r, r, false );
		break;
	case 3:
		Con_DefaultColor( r, g, b, false );
		break;
	default:
		Cvar_DirectSet( &con_color, con_color.def_string );
		break;
	}

	ClearBits( con_color.flags, FCVAR_CHANGED );
}

/*
================
Con_ClearNotify
================
*/
void Con_ClearNotify( void )
{
	for( int i = 0; i < CON_LINES_COUNT; i++ )
		CON_LINES( i ).addtime = 0.0;
}

/*
================
Con_ClearTyping
================
*/
static void Con_ClearTyping( void )
{
	Con_ClearField( &con.input );

	Cmd_AutoCompleteClear();
}

/*
================
Con_MessageMode_f
================
*/
static void Con_MessageMode_f( void )
{
	g_messagemode_privileged = Cmd_CurrentCommandIsPrivileged();

	if( Cmd_Argc() == 2 )
		Q_strncpy( con.chat_cmd, Cmd_Argv( 1 ), sizeof( con.chat_cmd ));
	else Q_strncpy( con.chat_cmd, "say", sizeof( con.chat_cmd ));

	Key_SetKeyDest( key_message );
}

/*
================
Con_MessageMode2_f
================
*/
static void Con_MessageMode2_f( void )
{
	g_messagemode_privileged = Cmd_CurrentCommandIsPrivileged();

	Q_strncpy( con.chat_cmd, "say_team", sizeof( con.chat_cmd ));
	Key_SetKeyDest( key_message );
}

/*
================
Con_ToggleConsole_f
================
*/
void Con_ToggleConsole_f( void )
{
	if( !host.allow_console || UI_CreditsActive( ))
		return; // disabled

	SCR_EndLoadingPlaque();

	// show console only in game, from menu, or to close console
	if( cls.state != ca_active && cls.key_dest != key_menu && cls.key_dest != key_console )
		return;

	Con_ClearTyping();
	Con_ClearNotify();

	if( cls.key_dest == key_console )
	{
		// closing console
		if( cls.state != ca_active || Con_BackgroundMapActive( ))
		{
			// not in game or in background mode - return to menu
			// UI_SetActiveMenu(true) reactivates menu without resetting history
			UI_SetActiveMenu( true );
		}
		else
		{
			// in game - return to game
			UI_SetActiveMenu( false );
		}
	}
	else
	{
		// opening console - just switch key_dest, don't call UI_SetActiveMenu
		// which would reset menu state via on_menu_hide()
		Key_SetKeyDest( key_console );
	}
}

/*
================
Con_SetTimes_f
================
*/
static void Con_SetTimes_f( void )
{
	if( Cmd_Argc() != 2 )
	{
		Con_Printf( S_USAGE "contimes <n lines>\n" );
		return;
	}

	int newtimes = Q_atoi( Cmd_Argv( 1 ) );
	con.num_times = bound( CON_TIMES, newtimes, CON_MAX_TIMES );
}

/*
================
Con_FixTimes

Notifies the console code about the current time
(and shifts back times of other entries when the time
went backwards)
================
*/
static void Con_FixTimes( void )
{
	if( con.lines_count <= 0 ) return;

	double diff = cl.time - CON_LINES_LAST().addtime;
	if( diff >= 0.0 ) return; // nothing to fix

	for( int i = 0; i < con.lines_count; i++ )
		CON_LINES( i ).addtime += diff;
}

/*
================
Con_DeleteLine

Deletes the first line from the console history.
================
*/
static void Con_DeleteLine( void )
{
	if( con.lines_count == 0 )
		return;
	con.lines_count--;
	con.lines_first = (con.lines_first + 1) % con.maxlines;

	con.sel.anchor_line--;
	con.sel.caret_line--;

	if( con.sel.anchor_line < 0 || con.sel.caret_line < 0 )
		Con_ClearSelection();
}

/*
================
Con_DeleteLastLine

Deletes the last line from the console history.
================
*/
static void Con_DeleteLastLine( void )
{
	if( con.lines_count == 0 )
		return;
	con.lines_count--;

	if( con.sel.anchor_line >= con.lines_count || con.sel.caret_line >= con.lines_count )
		Con_ClearSelection();
}

/*
================
Con_BytesLeft

Checks if there is space for a line of the given length, and if yes, returns a
pointer to the start of such a space, and NULL otherwise.
================
*/
static char *Con_BytesLeft( int length )
{
	if( length > con.bufsize )
		return NULL;

	if( con.lines_count == 0 )
	{
		return con.buffer;
	}
	else
	{
		char	*firstline_start = con.lines[con.lines_first].start;
		char	*lastline_onepastend = CON_LINES_LAST().start + CON_LINES_LAST().length;

		// the buffer is cyclic, so we first have two cases...
		if( firstline_start < lastline_onepastend ) // buffer is contiguous
		{
			// put at end?
			if( length <= con.buffer + con.bufsize - lastline_onepastend )
				return lastline_onepastend;
			// put at beginning?
			else if( length <= firstline_start - con.buffer )
				return con.buffer;

			return NULL;
		}
		else
		{
			// buffer has a contiguous hole
			if( length <= firstline_start - lastline_onepastend )
				return lastline_onepastend;

			return NULL;
		}
	}
}

/*
================
Con_AddLine

Appends a given string as a new line to the console.
================
*/
static void Con_AddLine( const char *line, int length, qboolean newline )
{
	char *putpos;

	if( !con.initialized || !con.buffer )
		return;

	Con_FixTimes();
	length++;	// reserve space for term

	ASSERT( length < CON_TEXTSIZE );

	while( !( putpos = Con_BytesLeft( length )) || con.lines_count >= con.maxlines )
		Con_DeleteLine();

	con_lineinfo_t *p;
	if( newline )
	{
		int inherit = -1;

		// continuation of a wrapped line keeps its level
		if( con.lines_count > 0 && CON_LINES_LAST().wrapped )
			inherit = CON_LINES_LAST().level;

		memcpy( putpos, line, length );
		putpos[length - 1] = '\0';
		con.lines_count++;

		p = &CON_LINES_LAST();
		p->start = putpos;
		p->length = length;
		p->addtime = cl.time;
		p->wrapped = false;
		p->level = inherit >= 0 ? inherit : Con_ClassifyLine( putpos );
	}
	else
	{
		p = &CON_LINES_LAST();
		putpos = p->start + Q_strlen( p->start );
		memcpy( putpos, line, length - 1 );
		p->length = Q_strlen( p->start );
		putpos[p->length] = '\0';
		p->addtime = cl.time;
		p->length++;
	}
}

/*
================
Con_GetSafeArea

================
*/
static void Con_GetSafeArea( int lines, wrect_t *rc )
{
	rc->left = refState.width * host.window_insets[0];
	rc->right = refState.width - (int)( refState.width * host.window_insets[2] );
	rc->top = refState.height * host.window_insets[1];
	rc->bottom = Q_min( lines, refState.height - (int)( refState.height * host.window_insets[3] ));
}

/*
================
Con_LayoutButtons

================
*/
static void Con_LayoutButtons( const wrect_t *safe )
{
	int pad = con.curFont->charWidths[' '];
	int right = safe->right - pad;
	int top = safe->bottom - con.curFont->charHeight * 2;

	// right aligned on the input line
	for( int i = CON_BUTTON_LEGACY_COUNT - 1; i >= 0; i-- )
	{
		wrect_t *rc = &con.buttons[i];
		int width;

		CL_DrawStringLen( con.curFont, con_buttons[i], &width, NULL, 0 );

		rc->left = right - width - pad * 2;
		rc->right = right;
		rc->top = top;
		rc->bottom = top + con.curFont->charHeight;
		right = rc->left - pad;
	}
}

/*
================
Con_CheckResize

If the line width has changed, reformat the buffer.
================
*/
static void Con_CheckResize( void )
{
	int	charWidth = 8;

	if( con.curFont && con.curFont->hFontTexture )
		charWidth = con.curFont->charWidths['O'] - 1;

	wrect_t safe;
	Con_GetSafeArea( refState.height, &safe );

	int width = (( safe.right - safe.left ) / charWidth ) - 2;

	if( Con_NewStyle( ) && ref.initialized )
	{
		wrect_t pr;
		Con_PanelRect( &pr );
		width = (( pr.right - pr.left ) / charWidth ) - 6;
	}

	if( !ref.initialized ) width = (640 / 5);

	if( !Con_NewStyle( ))
	{
		// don't let typed text go under the buttons
		int buttons = 0;
		if( con.curFont )
		{
			Con_LayoutButtons( &safe );
			buttons = ( safe.right - con.buttons[0].left ) / charWidth;
		}

		con.input.widthInChars = width - buttons;
	}
	else if( con.input.widthInChars <= 0 )
		con.input.widthInChars = width;

	if( width == con.linewidth )
		return;

	Con_ClearNotify();
	con.linewidth = width;
	con.backscroll = 0;
}

/*
================
Con_PageUp
================
*/
void Con_PageUp( int lines )
{
	con.backscroll += abs( lines );
}

/*
================
Con_PageDown
================
*/
void Con_PageDown( int lines )
{
	con.backscroll -= abs( lines );
}

/*
================
Con_Top
================
*/
static void Con_Top( void )
{
	con.backscroll = CON_MAXLINES;
}

/*
================
Con_Bottom
================
*/
void Con_Bottom( void )
{
	con.backscroll = 0;
}

/*
================
Con_Visible
================
*/
int GAME_EXPORT Con_Visible( void )
{
	return (con.vislines > 0);
}

/*
================
Con_FixedFont
================
*/
qboolean Con_FixedFont( void )
{
	return CL_FixedFont( con.curFont );
}


/*
================
Con_LoadConsoleFont

INTERNAL RESOURCE
================
*/
static void Con_LoadConsoleFont( int fontNumber, cl_font_t *font )
{
	qboolean success = false;
	float scale = con_fontscale.value;

	if( font->valid )
		return; // already loaded

	if( con_oldfont.value )
	{
		success = Con_LoadVariableWidthFont( "gfx/conchars.fnt", font, scale, &con_fontrender, TF_FONT|TF_NEAREST );
	}
	else
	{
		string path;
		dword crc = 0;

		// replace default fonts.wad textures by current charset's font
		if( !CRC32_File( &crc, "fonts.wad" ) || crc == 0x3c0a0029 )
		{
			if( Q_snprintf( path, sizeof( path ),
				"font%i_%s.fnt", fontNumber, Cvar_VariableString( "con_charset" )) > 0 )
			{
				success = Con_LoadVariableWidthFont( path, font, scale, &con_fontrender, TF_FONT|TF_NEAREST );
			}
		}

		if( !success )
		{
			Q_snprintf( path, sizeof( path ), "fonts/font%i", fontNumber );
			success = Con_LoadVariableWidthFont( path, font, scale, &con_fontrender, TF_FONT|TF_NEAREST );
		}
	}

	if( !success )
	{
		// quake fixed font as fallback
		// keep source to print directly into conback image
		if( !Con_LoadFixedWidthFont( "gfx/conchars", font, scale, &con_fontrender, TF_FONT|TF_NEAREST|TF_KEEP_SOURCE ))
			Con_DPrintf( S_ERROR "failed to load console font\n" );
	}
}

/*
================
Con_LoadConchars
================
*/
static void Con_LoadConchars( void )
{
	// load all the console fonts
	for( int i = 0; i < CON_NUMFONTS; i++ )
		Con_LoadConsoleFont( i, con.chars + i );

	// select properly fontsize
	int fontSize;
	if( con_fontnum.value >= 0 && con_fontnum.value <= CON_NUMFONTS - 1 )
		fontSize = con_fontnum.value;
	else if( refState.width <= 640 )
		fontSize = 0;
	else if( refState.width >= 1280 )
		fontSize = 2;
	else fontSize = 1;

	if( fontSize > CON_NUMFONTS - 1 )
		fontSize = CON_NUMFONTS - 1;

	// sets the current font
	con.curFont = &con.chars[fontSize];
}

/*
============================
Con_UtfProcessChar

Convert utf char to current font's single-byte encoding
============================
*/
int Con_UtfProcessCharForce( int in )
{
	// TODO: get rid of global state where possible
	static utfstate_t state = { 0 };

	uint32_t ch = Q_DecodeUTF8( &state, in );

	if( g_codepage == 1251 )
		return Q_UnicodeToCP1251( ch );
	if( g_codepage == 1252 )
		return Q_UnicodeToCP1252( ch );

	return '?'; // not implemented yet
}

int GAME_EXPORT Con_UtfProcessChar( int in )
{
	if( !cls.accept_utf8 ) // incoming character is not a UTF-8 sequence
		return in;

	// otherwise, decode it and convert to selected codepage
	return Con_UtfProcessCharForce( in );
}

/*
=================
Con_UtfMoveLeft

get position of previous printful char
=================
*/
int Con_UtfMoveLeft( char *str, int pos )
{
	utfstate_t state = { 0 };
	int k = 0;

	if( !cls.accept_utf8 ) // incoming character is not a UTF-8 sequence
		return pos - 1;

	if( pos == 1 )
		return 0;

	for( int i = 0; i < pos - 1; i++ )
	{
		if( Q_DecodeUTF8( &state, (byte)str[i] ))
			k = i + 1;
	}

	return k;
}

/*
=================
Con_UtfMoveRight

get next of previous printful char
=================
*/
int Con_UtfMoveRight( char *str, int pos, int length )
{
	utfstate_t state = { 0 };

	if( !cls.accept_utf8 ) // incoming character is not a UTF-8 sequence
		return pos + 1;

	for( int i = pos; i <= length; i++ )
	{
		if( Q_DecodeUTF8( &state, (byte)str[i] ))
			return i + 1;
	}

	return pos + 1;
}

static void Con_DrawCharToConback( int num, const byte *conchars, byte *dest )
{
	int row = num >> 4;
	int col = num & 15;
	const byte *source = conchars + (row << 10) + (col << 3);

	int drawline = 8;

	while( drawline-- )
	{
		for( int x = 0; x < 8; x++ )
			if( source[x] != 255 )
				dest[x] = 0x60 + source[x];
		source += 128;
		dest += 320;
	}

}

/*
====================
Con_GetFont

====================
*/
cl_font_t *Con_GetFont( int num )
{
	num = bound( 0, num, CON_NUMFONTS - 1 );
	return &con.chars[num];
}

/*
====================
Con_GetCurFont

====================
*/
cl_font_t *Con_GetCurFont( void )
{
	return con.curFont;
}

/*
====================
Con_DrawStringLen

compute string width and height in screen pixels
====================
*/
void GAME_EXPORT Con_DrawStringLen( const char *pText, int *length, int *height )
{
	CL_DrawStringLen( con.curFont, pText, length, height, FONT_DRAW_UTF8 );
}

/*
====================
Con_DrawString

client version of routine
====================
*/
int Con_DrawString( int x, int y, const char *string, const rgba_t setColor )
{
	return CL_DrawString( x, y, string, setColor, con.curFont, FONT_DRAW_UTF8 );
}

/*
================
Con_Init
================
*/
void Con_Init( void )
{
	if( host.type == HOST_DEDICATED )
		return; // dedicated server already have console

	// must be init before startup video subsystem
	Cvar_RegisterVariable( &scr_conspeed );
	Cvar_RegisterVariable( &con_notifytime );
	Cvar_RegisterVariable( &con_fontsize );
	Cvar_RegisterVariable( &con_charset );
	Cvar_RegisterVariable( &con_fontscale );
	Cvar_RegisterVariable( &con_fontrender );
	Cvar_RegisterVariable( &con_fontnum );
	Cvar_RegisterVariable( &con_color );
	Cvar_RegisterVariable( &scr_drawversion );
	Cvar_RegisterVariable( &con_oldfont );
	Cvar_RegisterVariable( &con_showcompletion );
	Cvar_RegisterVariable( &con_style );
	Cvar_RegisterVariable( &con_px );
	Cvar_RegisterVariable( &con_py );
	Cvar_RegisterVariable( &con_pw );
	Cvar_RegisterVariable( &con_ph );
	Cvar_RegisterVariable( &con_bgcolor );
	Cvar_RegisterVariable( &con_bgalpha );
	Cmd_AddCommand( "con_clearbg", Con_ClearBg_f, "toggle a fully transparent console background" );
	Cvar_RegisterVariable( &con_bgimage );
	Cvar_RegisterVariable( &con_bgimagealpha );
	Cvar_RegisterVariable( &con_accent );
	Cvar_RegisterVariable( &con_color_info );
	Cvar_RegisterVariable( &con_color_warn );
	Cvar_RegisterVariable( &con_color_error );
	Cvar_RegisterVariable( &con_color_cmd );

	// init the console buffer
	con.bufsize = CON_TEXTSIZE;
	con.buffer = (char *)Z_Calloc( con.bufsize );
	con.maxlines = CON_MAXLINES;
	con.lines = (con_lineinfo_t *)Z_Calloc( con.maxlines * sizeof( *con.lines ));
	con.lines_first = con.lines_count = 0;
	con.num_times = CON_TIMES; // default as 4
	con.levelmask = CON_LVLMASK_ALL;
	con.bgimage_dirty = true;
	Con_ClearField( &con.filter );
	Con_UpdateStyleCvars( true );

	Con_CheckResize();

	Con_ClearField( &con.input );

	Con_ClearField( &con.chat );
	con.chat.widthInChars = con.linewidth;

	Cmd_AddCommand( "toggleconsole", Con_ToggleConsole_f, "opens or closes the console" );
	Cmd_AddRestrictedCommand( "clear", Con_Clear_f, "clear console history" );
	Cmd_AddCommand( "messagemode", Con_MessageMode_f, "enable message mode \"say\"" );
	Cmd_AddCommand( "messagemode2", Con_MessageMode2_f, "enable message mode \"say_team\"" );
	Cmd_AddCommand( "contimes", Con_SetTimes_f, "change number of console overlay lines (4-64)" );
	con.initialized = true;

	Con_Printf( "Console initialized.\n" );
}

/*
================
Con_Shutdown
================
*/
void Con_Shutdown( void )
{
	con.initialized = false;

	if( con.buffer )
		Mem_Free( con.buffer );

	if( con.lines )
		Mem_Free( con.lines );

	con.buffer = NULL;
	con.lines = NULL;
	Con_SaveHistory( &con.history );
}

/*
================
Con_Print

Handles cursor positioning, line wrapping, etc
All console printing must go through this in order to be displayed
If no console is visible, the notify window will pop up.
================
*/
void Con_Print( const char *txt )
{
	static qboolean cr_pending = false;
	static qboolean colorstring = false;
	static char buf[MAX_PRINT_MSG];
	static int  lastlength = 0;
	static int  bufpos = 0;
	static int  charpos = 0;

	qboolean norefresh = false;
	int		c, mask = 0;

	// client not running
	if( !con.initialized || !con.buffer )
		return;

	if( txt[0] == 2 )
	{
		// go to colored text
		if( Con_FixedFont( ))
			mask = 128;
		txt++;
	}

	if( txt[0] == 3 )
	{
		norefresh = true;
		txt++;
	}

	for( ; *txt; txt++ )
	{
		if( cr_pending )
		{
			Con_DeleteLastLine();
			cr_pending = false;
		}
		c = *txt;

		switch( c )
		{
		case '\0':
			break;
		case '\r':
			if( txt[1] != '\n' )
			{
				Con_AddLine( buf, bufpos, true );
				lastlength = CON_LINES_LAST().length;
				cr_pending = true;
				bufpos = 0;
				charpos = 0;
			}
			break;
		case '\n':
			Con_AddLine( buf, bufpos, true );
			lastlength = CON_LINES_LAST().length;
			bufpos = 0;
			charpos = 0;
			break;
		default:
			buf[bufpos++] = c | mask;

			if( IsColorString( txt ))
			{
				// first color string character
				colorstring = true;
			}
			else if( colorstring )
			{
				// second color string character
				colorstring = false;
			}
			else
			{
				// not a color string, move char counter
				charpos++;
			}

			if(( bufpos >= sizeof( buf ) - 1 ) || charpos >= ( con.linewidth - 1 ))
			{
				Con_AddLine( buf, bufpos, true );
				CON_LINES_LAST().wrapped = true;
				lastlength = CON_LINES_LAST().length;
				bufpos = 0;
				charpos = 0;
			}
			break;
		}
	}

	if( norefresh ) return;

	// custom renderer cause problems while updates screen on-loading
	if( SV_Active() && cls.state < ca_active && !cl.video_prepped && !cls.disable_screen )
	{
		if( bufpos != 0 )
		{
			Con_AddLine( buf, bufpos, lastlength != 0 );
			lastlength = 0;
			bufpos = 0;
			charpos = 0;
		}

		// FIXME: disable updating screen, because when texture is bound any console print
		// can re-bound it to console font texture
#if 0
		if( !inupdate )
		{
			inupdate = true;
			SCR_UpdateScreen ();
			inupdate = false;
		}
#endif
	}
}

/*
================
Con_NXPrintfv

Draw a single debug line with specified height, color and time to live
================
*/
static void Con_NXPrintfv( keydest_t key_dest, const con_nprint_t *info, const char *fmt, va_list va )
{
	if( info->index < 0 || info->index >= ARRAYSIZE( con.notify ))
		return;

	Q_vsnprintf( con.notify[info->index].szNotify, sizeof( con.notify[info->index].szNotify ), fmt, va );

	// setup values
	con.notify[info->index].key_dest = key_dest;
	con.notify[info->index].expire = host.realtime + info->time_to_live;
	MakeRGBA( con.notify[info->index].color, (byte)(info->color[0] * 255), (byte)(info->color[1] * 255), (byte)(info->color[2] * 255), 255 );
	con.draw_notify = true;
}

/*
================
Con_NPrint

Draw a single debug line with specified height
================
*/
void GAME_EXPORT Con_NPrintf( int idx, const char *fmt, ... )
{
	va_list	args;
	con_nprint_t info =
	{
		.index = idx,
		.time_to_live = 4.0f,
		.color = { 1.0f, 1.0f, 1.0f },
	};

	va_start( args, fmt );
	Con_NXPrintfv( key_game, &info, fmt, args );
	va_end( args );
}

/*
================
Con_NXPrint

Draw a single debug line with specified height, color and time to live
================
*/
void GAME_EXPORT Con_NXPrintf( con_nprint_t *info, const char *fmt, ... )
{
	va_list	args;

	if( !info ) return;

	va_start( args, fmt );
	Con_NXPrintfv( key_game, info, fmt, args );
	va_end( args );
}

/*
================
UI_NPrint

Draw a single debug line with specified height (menu version)
================
*/
void GAME_EXPORT UI_NPrintf( int idx, const char *fmt, ... )
{
	va_list	args;
	con_nprint_t info =
	{
		.index = idx,
		.time_to_live = 4.0f,
		.color = { 1.0f, 1.0f, 1.0f },
	};

	va_start( args, fmt );
	Con_NXPrintfv( key_menu, &info, fmt, args );
	va_end( args );
}

/*
================
UI_NXPrint

Draw a single debug line with specified height, color and time to live (menu version)
================
*/
void GAME_EXPORT UI_NXPrintf( con_nprint_t *info, const char *fmt, ... )
{
	va_list	args;

	if( !info ) return;

	va_start( args, fmt );
	Con_NXPrintfv( key_menu, info, fmt, args );
	va_end( args );
}

/*
=============================================================================

EDIT FIELDS

=============================================================================
*/
/*
================
Con_ClearField
================
*/
static void Con_ClearField( field_t *edit )
{
	memset( edit->buffer, 0, sizeof( edit->buffer ));
	edit->cursor = 0;
	edit->scroll = 0;
}

/*
================
Field_Set
================
*/
MAYBE_UNUSED static void Field_Set( field_t *f, const char *string )
{
	f->scroll = 0;
	f->cursor = Q_strncpy( f->buffer, string, sizeof( f->buffer ));
}

/*
================
Field_Paste
================
*/
static void Field_Paste( field_t *edit )
{
	char *cbd = Sys_GetClipboardData();
	if( !cbd ) return;

	// send as if typed, so insert / overstrike works properly
	int pasteLen = Q_strlen( cbd );
	for( int i = 0; i < pasteLen; i++ )
	{
		// every pasted line is executed in console, like in terminal
		if( cbd[i] == '\n' && edit == &con.input )
		{
			if( !COM_StringEmpty( con.input.buffer ))
				Key_Console( K_ENTER );
		}
		else
		{
			Field_CharEvent( edit, cbd[i] );
		}
	}
}

/*
=================
Field_GoTo

=================
*/
static void Field_GoTo( field_t *edit, int pos )
{
	edit->cursor = pos;
	edit->scroll = Q_max( 0, edit->cursor - edit->widthInChars );
}

/*
=================
Field_KeyDownEvent

Performs the basic line editing functions for the console,
in-game talk, and menu fields

Key events are used for non-printable characters, others are gotten from char events.
=================
*/
static void Field_KeyDownEvent( field_t *edit, int key )
{
	// shift-insert is paste
	if((( key == K_INS ) || ( key == K_KP_INS )) && Key_IsDown( K_SHIFT ))
	{
		Field_Paste( edit );
		return;
	}

	int len = Q_strlen( edit->buffer );

	if( key == K_DEL )
	{
		if( edit->cursor < len )
			memmove( edit->buffer + edit->cursor, edit->buffer + edit->cursor + 1, len - edit->cursor );
		return;
	}

	if( key == K_BACKSPACE || key == K_X_BUTTON )
	{
		if( edit->cursor > 0 )
		{
			int newcursor = Con_UtfMoveLeft( edit->buffer, edit->cursor );
			memmove( edit->buffer + newcursor, edit->buffer + edit->cursor, len - edit->cursor + 1 );
			edit->cursor = newcursor;
			if( edit->scroll ) edit->scroll--;
		}
		return;
	}

	if( key == K_RIGHTARROW || key == K_DPAD_RIGHT )
	{
		if( edit->cursor < len ) edit->cursor = Con_UtfMoveRight( edit->buffer, edit->cursor, edit->widthInChars );
		if( edit->cursor >= edit->scroll + edit->widthInChars && edit->cursor <= len )
			edit->scroll++;
		return;
	}

	if( key == K_LEFTARROW || key == K_DPAD_LEFT )
	{
		if( edit->cursor > 0 ) edit->cursor = Con_UtfMoveLeft( edit->buffer, edit->cursor );
		if( edit->cursor < edit->scroll ) edit->scroll--;
		return;
	}

	if( key == K_HOME || ( Q_tolower(key) == 'a' && Key_IsDown( K_CTRL )))
	{
		Field_GoTo( edit, 0 );
		return;
	}

	if( key == K_END || ( Q_tolower(key) == 'e' && Key_IsDown( K_CTRL )))
	{
		Field_GoTo( edit, len );
		return;
	}

	if( key == K_INS )
	{
		host.key_overstrike = !host.key_overstrike;
		return;
	}
}

/*
==================
Field_CharEvent
==================
*/
static void Field_CharEvent( field_t *edit, int ch )
{
	if( ch == 'v' - 'a' + 1 )
	{
		// ctrl-v is paste
		Field_Paste( edit );
		return;
	}

	if( ch == 'c' - 'a' + 1 )
	{
		// ctrl-c clears the field
		Con_ClearField( edit );
		return;
	}

	int len = Q_strlen( edit->buffer );

	if( ch == 'a' - 'a' + 1 )
	{
		// ctrl-a is home
		Field_GoTo( edit, 0 );
		return;
	}

	if( ch == 'e' - 'a' + 1 )
	{
		// ctrl-e is end
		Field_GoTo( edit, len );
		return;
	}

	// ignore any other non printable chars
	if( ch < 32 ) return;

	if( host.key_overstrike )
	{
		if ( edit->cursor == MAX_STRING - 1 ) return;
		edit->buffer[edit->cursor] = ch;
		edit->cursor++;
	}
	else
	{
		// insert mode
		if ( len == MAX_STRING - 1 ) return; // all full
		memmove( edit->buffer + edit->cursor + 1, edit->buffer + edit->cursor, len + 1 - edit->cursor );
		edit->buffer[edit->cursor] = ch;
		edit->cursor++;
	}

	if( edit->cursor >= edit->widthInChars ) edit->scroll++;
	if( edit->cursor == len + 1 ) edit->buffer[edit->cursor] = 0;
}

/*
==================
Field_DrawInputLine
==================
*/
static int Field_DrawInputLine( int x, int y, const field_t *edit, byte alpha, qboolean cursor )
{
	char str[MAX_SYSPATH];
	rgba_t colorDefault;
	const int prestep = bound( 0, edit->scroll, sizeof( edit->buffer ) - 1 );
	const int drawLen = bound( 0, edit->widthInChars, sizeof( str ));
	const int cursorCharPos = bound( 0, edit->cursor - prestep, sizeof( str ));

	memcpy( colorDefault, g_color_table[ColorIndex( COLOR_DEFAULT )], 3 * sizeof( colorDefault[0] ));
	colorDefault[3] = alpha;

	Q_strncpy( str, edit->buffer + prestep, drawLen );

	// draw it
	CL_DrawString( x, y, str, colorDefault, con.curFont, FONT_DRAW_UTF8 );

	// calc cursor position
	str[cursorCharPos] = 0;
	int curPos;
	CL_DrawStringLen( con.curFont, str, &curPos, NULL, FONT_DRAW_UTF8 );

	// draw the cursor
	if( !cursor || (int)( host.realtime * 4 ) & 1 )
		return curPos; // off blink

	CL_DrawCharacter( x + curPos, y, host.key_overstrike ? '|' : '_', colorDefault, con.curFont, 0 );

	return curPos;
}

/*
=============================================================================

CONSOLE HISTORY HANDLING

=============================================================================
*/
/*
===================
Con_HistoryFromField

===================
*/
static void Con_HistoryFromField( history_line_t *dst, const field_t *src )
{
	Q_strncpy( dst->buffer, src->buffer, sizeof( dst->buffer ));
	dst->cursor = src->cursor;
	dst->scroll = src->scroll;
}

/*
===================
Con_HistoryToField

===================
*/
static void Con_HistoryToField( field_t *dst, const history_line_t *src )
{
	Q_strncpy( dst->buffer, src->buffer, sizeof( dst->buffer ));
	dst->cursor = src->cursor;
	dst->scroll = src->scroll;
}

/*
===================
Con_HistoryUp

===================
*/
static void Con_HistoryUp( con_history_t *self, field_t *in )
{
	if( self->line == self->next )
		Con_HistoryFromField( &self->backup, in );
	else
		Con_HistoryFromField( &self->lines[self->line % CON_HISTORY], in );

	if(( self->next - self->line ) < CON_HISTORY )
		self->line = Q_max( 0, self->line - 1 );

	Con_HistoryToField( in, &self->lines[self->line % CON_HISTORY] );
}

/*
===================
Con_HistoryDown

===================
*/
static void Con_HistoryDown( con_history_t *self, field_t *in )
{
	Con_HistoryFromField( &self->lines[self->line % CON_HISTORY], in );

	self->line = Q_min( self->next, self->line + 1 );
	if( self->line == self->next )
		Con_HistoryToField( in, &self->backup );
	else
		Con_HistoryToField( in, &self->lines[self->line % CON_HISTORY] );
}

/*
===================
Con_HistoryAppend
===================
*/
static void Con_HistoryAppend( con_history_t *self, const field_t *from )
{
	int prevLine = Q_max( 0, self->line - 1 );
	const char *buf = from->buffer;

	// skip backslashes
	if( from->buffer[0] == '\\' || from->buffer[1] == '/' )
		buf++;

	// only if non-empty
	if( !from->buffer[0] )
		return;

	// skip empty commands
	if( Q_isspace( buf ))
		return;

	// if not copy (don't ignore backslashes)
	if( !Q_strcmp( from->buffer, self->lines[prevLine % CON_HISTORY].buffer ))
		return;

	Con_HistoryFromField( &self->lines[self->next % CON_HISTORY], from );
	self->line = ++self->next;
}

static void Con_LoadHistory( con_history_t *self )
{
	file_t *fd = FS_Open( "console_history.txt", "rb", true );

	if( !fd )
		return;

	while( !FS_Eof( fd ))
	{
		history_line_t *f = &self->lines[self->next % CON_HISTORY];

		FS_Gets( fd, f->buffer, sizeof( f->buffer ));
		f->cursor = Q_strlen( f->buffer );
		f->scroll = 0;

		// skip empty lines
		if( f->cursor == 0 )
			continue;

		// skip repeating lines
		if( self->next > 0 )
		{
			const history_line_t *prev = &self->lines[(self->next - 1) % CON_HISTORY];
			if( !Q_stricmp( prev->buffer, f->buffer ))
				continue;
		}

		self->next++;
	}

	FS_Close( fd );

	for( int i = self->next; i < CON_HISTORY; i++ )
	{
		history_line_t *f = &self->lines[i];

		memset( f, 0, sizeof( *f ));
	}

	self->line = self->next;
}

static void Con_SaveHistory( con_history_t *self )
{
	// do not save history if nothing was executed
	if( self->next == 0 )
		return;

	int historyStart = self->next - CON_HISTORY;
	if( historyStart < 0 )
		historyStart = 0;

	file_t *f = FS_Open( "console_history.txt", "wb", true );

	if( !f )
	{
		Con_Printf( S_ERROR "%s: can't open %s for write\n", __func__, "console_history.txt" );
		return;
	}

	for( int i = historyStart; i < self->next; i++ )
	{
		const char *s = self->lines[i % CON_HISTORY].buffer;

		// HACKHACK: don't save lines that have something that looks like a password
		if( Q_stristr( s, "password" ) || Q_stristr( s, "_pw" ))
			continue;

		FS_Printf( f, "%s\n", s );
	}

	FS_Close( f );
}


/*
=============================================================================

CONSOLE LINE EDITING

=============================================================================
*/
static void Con_InputCompletion( void )
{
	if( Con_NewStyle( ))
	{
		Con_UpdateSuggestions();
		return;
	}

	if( !con_showcompletion.value )
		return;

	// keep a copy of console input
	con.input_completion = con.input;

	Con_CompleteCommand( &con.input_completion, false );
}

/*
=============================================================================

TEXT SELECTION

=============================================================================
*/
/*
================
Con_LineWidth

================
*/
static int Con_LineWidth( const char *s, int len )
{
	char buf[MAX_PRINT_MSG];
	int width;

	Q_strncpy( buf, s, Q_min( len + 1, (int)sizeof( buf )));
	CL_DrawStringLen( con.curFont, buf, &width, NULL, FONT_DRAW_UTF8 );

	return width;
}

/*
================
Con_LineOffsetAt

================
*/
static int Con_LineOffsetAt( char *s, int x )
{
	int len = Q_strlen( s );
	int prev = 0;

	for( int i = 0; i < len; )
	{
		int next = IsColorString( s + i ) ? i + 2 : Con_UtfMoveRight( s, i, len );
		int width = Con_LineWidth( s, next );

		// snap to the nearest character boundary
		if( x < ( prev + width ) / 2 )
			return i;

		prev = width;
		i = next;
	}

	return len;
}

/*
================
Con_TextAt

================
*/
static qboolean Con_TextAt( int x, int y, int *line, int *offset )
{
	if( !con.curFont || con.draw_lastline < 0 || con.draw_lastline >= CON_LINES_COUNT )
		return false;

	int i = con.draw_lastline;
	int top = con.draw_y;

	// walk up the same way as Con_DrawSolidConsole, notify-only lines aren't drawn
	while( i > con.draw_firstline && ( y < top || !Con_LineVisible( &CON_LINES( i ))))
	{
		if( Con_LineVisible( &CON_LINES( i )))
			top -= con.curFont->charHeight;
		i--;
	}

	*line = i;
	*offset = Con_LineOffsetAt( CON_LINES( i ).start, x - con.draw_x );

	return true;
}

/*
================
Con_SelectionRange

================
*/
static qboolean Con_SelectionRange( int line, int *from, int *to )
{
	if( !Con_HasSelection( ))
		return false;

	qboolean forward = con.sel.anchor_line < con.sel.caret_line || ( con.sel.anchor_line == con.sel.caret_line && con.sel.anchor_offset < con.sel.caret_offset );
	int start_line = forward ? con.sel.anchor_line : con.sel.caret_line;
	int start_offset = forward ? con.sel.anchor_offset : con.sel.caret_offset;
	int end_line = forward ? con.sel.caret_line : con.sel.anchor_line;
	int end_offset = forward ? con.sel.caret_offset : con.sel.anchor_offset;

	if( line < start_line || line > end_line )
		return false;

	int len = Q_strlen( CON_LINES( line ).start );
	*from = line == start_line ? Q_min( start_offset, len ) : 0;
	*to = line == end_line ? Q_min( end_offset, len ) : len;

	return true;
}

/*
================
Con_CopySelection

================
*/
static void Con_CopySelection( void )
{
	int first = Q_min( con.sel.anchor_line, con.sel.caret_line );
	int last = Q_max( con.sel.anchor_line, con.sel.caret_line );
	size_t size = 1;
	int from, to;

	if( !Con_HasSelection( ))
		return;

	// CP1251 and CP1252 characters take up to 3 bytes in UTF-8
	for( int i = first; i <= last; i++ )
	{
		if( Con_SelectionRange( i, &from, &to ))
			size += ( to - from ) * 3 + 1;
	}

	char *text = Z_Malloc( size );
	size_t len = 0;

	for( int i = first; i <= last; i++ )
	{
		const con_lineinfo_t *li = &CON_LINES( i );

		if( !Con_LineVisible( li ) || !Con_SelectionRange( i, &from, &to ))
			continue;

		for( int j = from; j < to; j++ )
		{
			byte c = li->start[j];

			if( IsColorString( li->start + j ))
			{
				j++;
				continue;
			}

			// console text is either UTF-8 or in the font codepage
			if( cls.accept_utf8 || c < 0x80 )
				text[len++] = c;
			else if( g_codepage == 1251 )
				len += Q_EncodeUTF8( text + len, Q_CP1251ToUnicode( c ));
			else
				len += Q_EncodeUTF8( text + len, Q_CP1252ToUnicode( c ));
		}

		if( i != last && !li->wrapped )
			text[len++] = '\n';
	}

	text[len] = '\0';
	Platform_SetClipboardText( text );
	Z_Free( text );
}

/*
================
Con_SelectAll

================
*/
static void Con_SelectAll( void )
{
	if( CON_LINES_COUNT == 0 )
		return;

	con.sel.anchor_line = 0;
	con.sel.anchor_offset = 0;
	con.sel.caret_line = CON_LINES_COUNT - 1;
	con.sel.caret_offset = Q_strlen( CON_LINES_LAST().start );
	con.sel.dragging = false;
}

/*
================
Con_ButtonAt

================
*/
static int Con_ButtonAt( int x, int y )
{
	const int count = Con_NewStyle( ) ? CON_BUTTON_COUNT : CON_BUTTON_LEGACY_COUNT;

	for( int i = 0; i < count; i++ )
	{
		const wrect_t *rc = &con.buttons[i];

		if( x >= rc->left && x < rc->right && y >= rc->top && y < rc->bottom )
			return i;
	}

	return -1;
}

/*
================
Con_IsButtonAt

================
*/
qboolean Con_IsButtonAt( int x, int y )
{
	return cls.key_dest == key_console && Con_ButtonAt( x, y ) >= 0;
}

/*
================
Con_MouseMove

================
*/
void Con_MouseMove( int x, int y )
{
	con.mouse_x = x;
	con.mouse_y = y;

	Con_DemoPanelDrag( x, y );

	if( Con_NewStyle( ) && con.drag.mode )
	{
		Con_DragUpdate( x, y );
		return;
	}

	if( !con.sel.dragging )
		return;

	if( Key_IsDown( K_MOUSE1 ))
		Con_TextAt( x, y, &con.sel.caret_line, &con.sel.caret_offset );
	else
		con.sel.dragging = false;
}

/*
================
Con_MouseClick

================
*/
static void Con_MouseClick( void )
{
	if( Con_NewStyle( ))
	{
		Con_MouseClickPanel();
		return;
	}

	switch( Con_ButtonAt( con.mouse_x, con.mouse_y ))
	{
	case CON_BUTTON_SELECT_ALL:
		Con_SelectAll();
		return;
	case CON_BUTTON_COPY:
		Con_CopySelection();
		return;
	case CON_BUTTON_PASTE:
		Field_Paste( &con.input );
		Con_InputCompletion();
		return;
	}

	Con_ClearSelection();

	if( Con_TextAt( con.mouse_x, con.mouse_y, &con.sel.anchor_line, &con.sel.anchor_offset ))
	{
		con.sel.caret_line = con.sel.anchor_line;
		con.sel.caret_offset = con.sel.anchor_offset;
		con.sel.dragging = true;
	}
}

/*
====================
Key_Console

Handles history and console scrollback
====================
*/
void Key_Console( int key )
{
	if( Con_NewStyle( ) && Con_PanelKey( key ))
		return;

	// exit the console by pressing MINUS on NSwitch
	// or both Back(Select)/Start buttons for everyone else
	if( key == K_BACK_BUTTON || key == K_START_BUTTON || key == K_ESCAPE )
	{
		if( cls.state == ca_active && !cl.background )
		{
			UI_SetActiveMenu( false ); // we are in game, prevent menu from drawing
			Key_SetKeyDest( key_game );
		}
		else
			UI_SetActiveMenu( true );
		return;
	}

	if( key == K_MOUSE1 )
	{
		Con_MouseClick();
		return;
	}

	// ctrl-L clears screen
	if( key == 'l' && Key_IsDown( K_CTRL ))
	{
		Cbuf_AddText( "clear\n" );
		return;
	}

	// enter or A finish the line
	if( key == K_ENTER || key == K_KP_ENTER || key == K_A_BUTTON )
	{
		// backslash text are commands, else chat
		if( con.input.buffer[0] == '\\' || ( con.input.buffer[0] == '/' && con.input.buffer[1] != '/' ))
			Cbuf_AddText( con.input.buffer + 1 ); // skip backslash
		else Cbuf_AddText( con.input.buffer ); // valid command
		Cbuf_AddText( "\n" );

		// echo to console
		Con_Printf( ">%s\n", con.input.buffer );

		// copy line to history buffer
		// just in case, remove all CR and LF characters pushing it to the history
		// not sure how they get even added in the first place
		COM_RemoveLineFeed( con.input.buffer, sizeof( con.input.buffer ));
		Con_HistoryAppend( &con.history, &con.input );

		Con_ClearField( &con.input );
		Con_Bottom();
		Con_ClearField( &con.input_completion );

		if( cls.state == ca_disconnected )
		{
			// force an update, because the command may take some time
			SCR_UpdateScreen ();
		}
		return;
	}

	// command completion
	if( key == K_TAB || key == K_L2_BUTTON || key == K_LTRIGGER )
	{
		Con_CompleteCommand( &con.input, true );
		Con_Bottom();
		Con_ClearField( &con.input_completion );
		return;
	}

	// command history (ctrl-p ctrl-n for unix style)
	if(( key == K_MWHEELUP && Key_IsDown( K_SHIFT )) || ( key == K_UPARROW ) || (( Q_tolower(key) == 'p' ) && Key_IsDown( K_CTRL )))
	{
		Con_HistoryUp( &con.history, &con.input );
		Con_InputCompletion();
		con_sugg_count = 0, con_sugg_sel = -1; // don't pop the list while browsing history
		return;
	}

	if(( key == K_MWHEELDOWN && Key_IsDown( K_SHIFT )) || ( key == K_DOWNARROW ) || (( Q_tolower(key) == 'n' ) && Key_IsDown( K_CTRL )))
	{
		Con_HistoryDown( &con.history, &con.input );
		Con_InputCompletion();
		con_sugg_count = 0, con_sugg_sel = -1;
		return;
	}

	// console scrolling
	if( key == K_PGUP || key == K_DPAD_UP )
	{
		Con_PageUp( 1 );
		return;
	}

	if( key == K_PGDN || key == K_DPAD_DOWN )
	{
		Con_PageDown( 1 );
		return;
	}

	if( key == K_MWHEELUP )
	{
		if( Key_IsDown( K_CTRL ))
			Con_PageUp( 8 );
		else Con_PageUp( 2 );
		return;
	}

	if( key == K_MWHEELDOWN )
	{
		if( Key_IsDown( K_CTRL ))
			Con_PageDown( 8 );
		else Con_PageDown( 2 );
		return;
	}

	// ctrl-home = top of console
	if( key == K_HOME && Key_IsDown( K_CTRL ))
	{
		Con_Top();
		return;
	}

	// ctrl-end = bottom of console
	if( key == K_END && Key_IsDown( K_CTRL ))
	{
		Con_Bottom();
		return;
	}

	// enable the OSK with button press
	if( key == K_Y_BUTTON )
	{
		Key_EnableTextInput( true, true );
		return;
	}

	// pass to the normal editline routine
	Field_KeyDownEvent( &con.input, key );
	Con_InputCompletion();
}

/*
================
Key_Message

In game talk message
================
*/
void Key_Message( int key )
{
	char	buffer[MAX_SYSPATH];

	if( key == K_ESCAPE || key == K_BACK_BUTTON )
	{
		Key_SetKeyDest( key_game );
		Con_ClearField( &con.chat );
		return;
	}

	if( key == K_ENTER || key == K_KP_ENTER || key == K_A_BUTTON )
	{
		if( con.chat.buffer[0] && cls.state == ca_active )
		{
			Q_snprintf( buffer, sizeof( buffer ), "%s \"%s\"\n", con.chat_cmd, con.chat.buffer );

			if( g_messagemode_privileged )
				Cbuf_AddText( buffer );
			else Cbuf_AddFilteredText( buffer );
		}

		Key_SetKeyDest( key_game );
		Con_ClearField( &con.chat );
		return;
	}

	Field_KeyDownEvent( &con.chat, key );
}

/*
==============================================================================

DRAWING

==============================================================================
*/
/*
================
Con_DrawInput

The input line scrolls horizontally if typing goes beyond the right edge
================
*/
static void Con_DrawInput( const wrect_t *safe )
{
	// don't draw anything (always draw if not active)
	if( cls.key_dest != key_console || !con.curFont )
		return;

	int y = safe->bottom - ( con.curFont->charHeight * 2 );
	CL_DrawCharacter( safe->left + con.curFont->charWidths[' '], y, ']', g_color_table[7], con.curFont, 0 );
	int x = Field_DrawInputLine( safe->left + con.curFont->charWidths[' ']*2, y, &con.input, 255, true );

	// HACKHACK: avoid rendering issues when scroll != 0
	if( con_showcompletion.value && con.input.scroll == 0 )
	{
		int len = Q_strlen( con.input.buffer );

		if( FBitSet( con_showcompletion.flags, FCVAR_CHANGED ))
		{
			Con_InputCompletion();
			ClearBits( con_showcompletion.flags, FCVAR_CHANGED );
		}

		// Con_CompleteCommand destroys the buffer. Need to figure out how to make it append only
		if( Q_strlen(con.input_completion.buffer) > len && !Q_strncmp( con.input.buffer, con.input_completion.buffer, len ))
		{
			con.input_completion.scroll = len;
			Field_DrawInputLine( safe->left + con.curFont->charWidths[' ']*2 + x, y, &con.input_completion, 128, false );
		}
	}
}

/*
================
Con_DrawButtons

================
*/
static void Con_DrawButtons( const wrect_t *safe )
{
	if( cls.key_dest != key_console || !con.curFont )
		return;

	Con_LayoutButtons( safe );

	for( int i = 0; i < CON_BUTTON_LEGACY_COUNT; i++ )
	{
		const wrect_t *rc = &con.buttons[i];
		rgba_t color;

		memcpy( color, g_color_table[7], sizeof( color ));

		// nothing to copy
		if( i == CON_BUTTON_COPY && !Con_HasSelection( ))
			color[3] = 96;

		ref.dllFuncs.FillRGBA( kRenderTransTexture, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, 0, 0, 0, 160 );
		CL_DrawString( rc->left + con.curFont->charWidths[' '], rc->top, con_buttons[i], color, con.curFont, 0 );
	}
}

/*
================
Con_DrawDebugLines

Custom debug messages
================
*/
static int Con_DrawDebugLines( void )
{
	notify_t *notify = con.notify;
	int	count = 0;
	int	y = 20;

	if( !con.curFont || !con.curFont->valid )
		return 0;

	int defaultX = refState.width / 4;
	int fontTall = con.curFont->charHeight + 1;

	for( int i = 0; i < ARRAYSIZE( con.notify ); i++, notify++ )
	{
		int x, len;

		if( host.realtime > notify->expire )
			continue;

		if( notify->key_dest != cls.key_dest )
			continue;

		Con_DrawStringLen( notify->szNotify, &len, NULL );
		x = refState.width - Q_max( defaultX, len ) - 10;

		if( y + fontTall > refState.height - 20 )
			return count;

		count++;
		y += fontTall;
		CL_DrawString( x, y, notify->szNotify, notify->color, con.curFont, FONT_DRAW_UTF8 | FONT_DRAW_NOLF );
	}

	return count;
}

/*
================
Con_DrawDebug

Draws the debug messages (not passed to console history)
================
*/
void Con_DrawDebug( void )
{
	static double	timeStart;

	if( scr_download.value != -1.0f )
	{
		string dlstring;
		int length;
		Q_snprintf( dlstring, sizeof( dlstring ), "Downloading [%d remaining]: ^2%s^7 %5.1f%% time %.f secs",
			host.downloadcount, host.downloadfile, scr_download.value, Platform_DoubleTime() - timeStart );

		Con_DrawStringLen( dlstring, &length, NULL );
		length = Q_max( length, 300 );
		int x = refState.width - length * 1.05f;
		int y = con.curFont->charHeight * 1.05f;
		Con_DrawString( x, y, dlstring, g_color_table[7] );
	}
	else
	{
		timeStart = host.realtime;
	}

	if( !host.allow_console || Con_BackgroundMapActive( ))
		return;

	if( con.draw_notify && !Con_Visible( ))
	{
		if( Con_DrawDebugLines() == 0 )
			con.draw_notify = false;
	}
}

/*
================
Con_DrawNotify

Draws the last few lines of output transparently over the game top
================
*/
static void Con_DrawNotify( void )
{
	double	time = cl.time;
	int	y = 0;

	if( !con.curFont ) return;

	int x = con.curFont->charWidths[' ']; // offset one space at left screen side

	if( host.allow_console && !Con_BackgroundMapActive( ))
	{
		for( int i = Q_max( 0, CON_LINES_COUNT - con.num_times ); i < CON_LINES_COUNT; i++ )
		{
			con_lineinfo_t	*l = &CON_LINES( i );

			if( l->addtime < ( time - con_notifytime.value ))
				continue;

			Con_DrawString( x, y, l->start, g_color_table[7] );
			y += con.curFont->charHeight;
		}
	}

	if( cls.key_dest == key_message )
	{
		string	buf;
		int	len;

		// update chatline position from client.dll
		if( clgame.dllFuncs.pfnChatInputPosition )
			clgame.dllFuncs.pfnChatInputPosition( &x, &y );

		Q_snprintf( buf, sizeof( buf ), "%s: ", con.chat_cmd );

		Con_DrawStringLen( buf, &len, NULL );
		Con_DrawString( x, y, buf, g_color_table[7] );

		Field_DrawInputLine( x + len, y, &con.chat, 255, true );
	}

	ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
}

/*
================
Con_DrawConsoleLine

Draws a line of the console; returns its height in lines.
If alpha is 0, the line is not drawn, but still wrapped and its height
returned.
================
*/
static int Con_DrawConsoleLine( const wrect_t *area, int y, int lineno, int topLimit, int maxwidth )
{
	con_lineinfo_t	*li = &CON_LINES( lineno );

	if( !li || !Con_LineVisible( li ))
		return 0;	// shown only at notify, or filtered out

	if( y >= topLimit )
	{
		float x = area->left + con.curFont->charWidths[' '];
		const byte *color = g_color_table[7];
		const char *text = li->start;
		char buf[MAX_PRINT_MSG];
		int from, to;

		if( maxwidth > 0 )
		{
			color = con.lvlcolor[bound( 0, li->level, CON_LVL_COUNT - 1 )];

			// faint tint behind warnings and errors
			if( li->level == CON_LVL_WARN || li->level == CON_LVL_ERROR )
				Con_Fill( area->left, y, area->right - area->left, con.curFont->charHeight, color, 22 );

			// text wrapped for a wider panel, cut it instead of drawing outside
			if( Con_LineWidth( text, Q_strlen( text )) > maxwidth )
			{
				Q_strncpy( buf, text, sizeof( buf ));
				buf[Con_LineOffsetAt( buf, maxwidth )] = '\0';
				text = buf;
			}
		}

		if( Con_SelectionRange( lineno, &from, &to ) && from < to )
		{
			int x1 = Con_LineWidth( li->start, from );
			int x2 = Con_LineWidth( li->start, to );

			ref.dllFuncs.FillRGBA( kRenderTransTexture, x + x1, y, x2 - x1, con.curFont->charHeight, 60, 100, 180, 160 );
		}

		CL_DrawString( x, y, text, color, con.curFont, FONT_DRAW_UTF8 );
	}

	return con.curFont->charHeight;
}

/*
================
Con_LastVisibleLine

Calculates the last visible line index and how much to show
of it based on con.backscroll.
================
*/
static void Con_LastVisibleLine( int *lastline )
{
	int lines_seen = 0;

	con.backscroll = Q_max( 0, con.backscroll );
	*lastline = 0;

	// now count until we saw con_backscroll actual lines
	for( int i = CON_LINES_COUNT - 1; i >= 0; i-- )
	{
		// filtered out lines don't take any space
		if( !Con_LineVisible( &CON_LINES( i )))
			continue;

		// line is the last visible line?
		*lastline = i;

		if( lines_seen + 1 > con.backscroll && lines_seen <= con.backscroll )
			return;

		lines_seen += 1;
	}

	// if we get here, no line was on screen - scroll so that one line is visible then.
	con.backscroll = Q_max( 0, lines_seen - 1 );
}

/*
================
Con_DrawConsole

Draws the console with the solid background
================
*/
static void Con_DrawClassicConsole( int lines )
{
	int	x, y;
	float	fraction;
	int	start;
	int	stringLen, charH;
	string	curbuild;
	byte	color[4];

	if( lines <= 0 ) return;

	// draw the background
	ref.dllFuncs.GL_SetRenderMode( kRenderNormal );
	ref.dllFuncs.Color4ub( 255, 255, 255, 255 ); // to prevent grab color from screenfade
	if( refState.width * 3 / 4 < refState.height && lines >= refState.height )
		ref.dllFuncs.R_DrawStretchPic( 0, lines - refState.height, refState.width, refState.height - refState.width * 3 / 4, 0, 0, 1, 1, R_GetBuiltinTexture( REF_BLACK_TEXTURE ));
	ref.dllFuncs.R_DrawStretchPic( 0, lines - refState.width * 3 / 4, refState.width, refState.width * 3 / 4, 0, 0, 1, 1, con.background );

	if( !con.curFont || !host.allow_console )
		return; // nothing to draw

	wrect_t safe;
	Con_GetSafeArea( lines, &safe );

	// draw current version
	memcpy( color, g_color_table[7], sizeof( color ));

	Q_snprintf( curbuild, MAX_STRING, XASH_ENGINE_NAME " %i/" XASH_VERSION " (%s-%s build %i)", PROTOCOL_VERSION, Q_buildos(), Q_buildarch(), Q_buildnum( ));

	Con_DrawStringLen( curbuild, &stringLen, &charH );

	start = safe.right - stringLen;
	fraction = lines / (float)refState.height;
	color[3] = Q_min( fraction * 2.0f, 1.0f ) * 255; // fadeout version number

#if XASH_MOBILE_PLATFORM
	// the top of the screen might be hidden by the on-screen keyboard panning
	Con_DrawString( start, safe.bottom - charH, curbuild, color );
#else
	Con_DrawString( start, safe.top, curbuild, color );
#endif

	// draw the text
	con.draw_lastline = -1;

	if( CON_LINES_COUNT > 0 )
	{
		int	ymax = safe.bottom - (con.curFont->charHeight * 2.0f);
		int	lastline;

		Con_LastVisibleLine( &lastline );
		y = ymax - con.curFont->charHeight;

		if( con.backscroll )
		{
			start = con.curFont->charWidths[' ']; // offset one space at left screen side

			// draw red arrows to show the buffer is backscrolled
			CL_SetFontColor( con.curFont, g_color_table[1] );
			for( x = 0; x < con.linewidth; x += 4 )
				CL_DrawCharacter( safe.left + ( x + 1 ) * start, y, '^', NULL, con.curFont, FONT_DRAW_NOCOLOR );
			y -= con.curFont->charHeight;
		}

		con.draw_lastline = lastline;
		con.draw_x = safe.left + con.curFont->charWidths[' '];
		con.draw_y = y;
		x = lastline;

		while( 1 )
		{
			y -= Con_DrawConsoleLine( &safe, y, x, safe.top + con.curFont->charHeight, 0 );

			// top of console buffer or console window
			if( x == 0 || y < safe.top + con.curFont->charHeight )
				break;
			x--;
		}

		con.draw_firstline = x;
	}

	// draw the input prompt, user text, and cursor if desired
	Con_DrawInput( &safe );
	Con_DrawButtons( &safe );

	y = lines - ( con.curFont->charHeight * 1.2f );
	SCR_DrawFPS( Q_max( y, 4 )); // to avoid to hide fps counter

	ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
}

/*
=============================================================================

PANEL CONSOLE (SourceSurge)

Floating, resizable console window with colored log levels, a filter bar,
a command / cvar suggestion list and customizable colors / background.

=============================================================================
*/
#define CON_DRAG_MOVE	BIT( 0 )
#define CON_DRAG_L	BIT( 1 )
#define CON_DRAG_R	BIT( 2 )
#define CON_DRAG_T	BIT( 3 )
#define CON_DRAG_B	BIT( 4 )
#define CON_GRIP	6

static void Con_SetRect( wrect_t *r, int l, int t, int rr, int b )
{
	r->left = l;
	r->top = t;
	r->right = rr;
	r->bottom = b;
}

static qboolean Con_PointIn( const wrect_t *r, int x, int y )
{
	return x >= r->left && x < r->right && y >= r->top && y < r->bottom;
}

static void Con_ShiftColor( rgba_t dst, const byte *src, int delta )
{
	for( int i = 0; i < 3; i++ )
		dst[i] = bound( 0, src[i] + delta, 255 );
	dst[3] = 255;
}

static void Con_ParseColor( convar_t *cv, rgba_t dst )
{
	int c[3] = { 255, 255, 255 };
	int n = sscanf( cv->string, "%i %i %i", &c[0], &c[1], &c[2] );

	if( n == 1 )
	{
		c[1] = c[2] = c[0];
	}
	else if( n != 3 )
	{
		// garbage, go back to the default
		Cvar_DirectSet( cv, cv->def_string );
		sscanf( cv->def_string, "%i %i %i", &c[0], &c[1], &c[2] );
	}

	MakeRGBA( dst, bound( 0, c[0], 255 ), bound( 0, c[1], 255 ), bound( 0, c[2], 255 ), 255 );
}

/*
================
Con_UpdateStyleCvars

Re-reads the color / image cvars when they change
================
*/
static void Con_UpdateStyleCvars( qboolean force )
{
	struct { convar_t *cv; byte *dst; } colors[] =
	{
		{ &con_bgcolor,      con.bgcolor },
		{ &con_accent,       con.accent },
		{ &con_color_info,   con.lvlcolor[CON_LVL_INFO] },
		{ &con_color_warn,   con.lvlcolor[CON_LVL_WARN] },
		{ &con_color_error,  con.lvlcolor[CON_LVL_ERROR] },
		{ &con_color_cmd,    con.lvlcolor[CON_LVL_CMD] },
	};

	for( int i = 0; i < ARRAYSIZE( colors ); i++ )
	{
		if( force || FBitSet( colors[i].cv->flags, FCVAR_CHANGED ))
		{
			Con_ParseColor( colors[i].cv, colors[i].dst );
			ClearBits( colors[i].cv->flags, FCVAR_CHANGED );
		}
	}

	if( FBitSet( con_bgimage.flags, FCVAR_CHANGED ))
	{
		con.bgimage_dirty = true;
		ClearBits( con_bgimage.flags, FCVAR_CHANGED );
	}

	if( FBitSet( con_style.flags, FCVAR_CHANGED ))
	{
		// going back to the classic console, let it pick its own color again
		if( !Con_NewStyle( ))
			SetBits( con_color.flags, FCVAR_CHANGED );
		ClearBits( con_style.flags, FCVAR_CHANGED );
	}

	if( con.bgimage_dirty && ref.initialized )
	{
		con.bgimage = 0;

		if( con_bgimage.string[0] )
		{
			int tex = ref.dllFuncs.GL_LoadTexture( con_bgimage.string, NULL, 0, TF_IMAGE );

			if( tex && tex != R_GetBuiltinTexture( REF_DEFAULT_TEXTURE ))
				con.bgimage = tex;
			else Con_Printf( S_WARN "con_bgimage: can't load %s\n", con_bgimage.string );
		}

		con.bgimage_dirty = false;
	}

	// inline ^7 resets to the normal text color of the panel
	if( Con_NewStyle( ))
		memcpy( g_color_table[7], con.lvlcolor[CON_LVL_INFO], sizeof( rgba_t ));
}

/*
================
Con_PanelRect

Panel position and size in screen pixels, clamped to the screen
================
*/
static void Con_PanelRect( wrect_t *r )
{
	wrect_t safe;
	int cw = 8, ch = 16;

	Con_GetSafeArea( refState.height, &safe );

	if( con.curFont )
	{
		cw = Q_max( con.curFont->charWidths['O'], 4 );
		ch = con.curFont->charHeight;
	}

	int sw = safe.right - safe.left;
	int sh = safe.bottom - safe.top;
	int w = Q_min( Q_max( (int)( con_pw.value * refState.width ), cw * 72 ), sw );
	int h = Q_min( Q_max( (int)( con_ph.value * refState.height ), ch * 14 ), sh );
	int x = bound( safe.left, (int)( con_px.value * refState.width ), safe.right - w );
	int y = bound( safe.top, (int)( con_py.value * refState.height ), safe.bottom - h );

	Con_SetRect( r, x, y, x + w, y + h );
}

/*
================
Con_ComputeLayout

Places every part of the panel, yoff is the slide animation offset
================
*/
static void Con_ComputeLayout( int yoff )
{
	con_layout_t *L = &con.lay;
	int ch = con.curFont->charHeight;
	int pad = con.curFont->charWidths[' '];
	int cw = Q_max( con.curFont->charWidths['O'] - 1, 1 );
	int rowh = ch + 8;
	wrect_t p;

	Con_PanelRect( &p );
	Con_SetRect( &L->panel, p.left, p.top + yoff, p.right, p.bottom + yoff );
	p = L->panel;

	Con_SetRect( &L->title, p.left, p.top, p.right, p.top + rowh );
	Con_SetRect( &L->toolbar, p.left, L->title.bottom, p.right, L->title.bottom + rowh );
	Con_SetRect( &L->input, p.left + 1, p.bottom - rowh - 1, p.right - 1, p.bottom - 1 );
	Con_SetRect( &L->log, p.left + 1, L->toolbar.bottom, p.right - 1, L->input.top );

	// toolbar buttons are right aligned
	int right = L->toolbar.right - pad - 3;
	for( int i = CON_BUTTON_COUNT - 1; i >= 0; i-- )
	{
		wrect_t *rc = &con.buttons[i];
		int width;

		CL_DrawStringLen( con.curFont, con_buttons[i], &width, NULL, 0 );
		Con_SetRect( rc, right - width - pad * 2, L->toolbar.top + 3, right, L->toolbar.bottom - 3 );
		right = rc->left - 3;
	}

	Con_SetRect( &L->filter, L->toolbar.left + pad, L->toolbar.top + 3,
		Q_max( L->toolbar.left + pad * 8, con.buttons[0].left - pad * 2 ), L->toolbar.bottom - 3 );

	L->input_x = L->input.left + pad + con.curFont->charWidths['>'] + pad;
	con.input.widthInChars = Q_max( 1, ( L->input.right - L->input_x - pad ) / cw );
	con.filter.widthInChars = Q_max( 1, ( L->filter.right - L->filter.left - pad * 2 ) / cw );
}

/*
=============================================================================

SUGGESTIONS

=============================================================================
*/
typedef struct
{
	const char *prefix;
	size_t      len;
	int         count;
	int         kind; // 0 - cvar, 1 - command / alias
} con_suggctx_t;

static void Con_SuggCallback( const char *key, const void *value, const void *desc, void *ptr )
{
	con_suggctx_t *ctx = (con_suggctx_t *)ptr;
	con_sugg_t *s;

	if( !key || key[0] == '@' || ctx->count >= CON_MAXSUGG )
		return;

	if( Q_strnicmp( key, ctx->prefix, ctx->len ))
		return;

	s = &con_sugg[ctx->count++];
	Q_strncpy( s->name, key, sizeof( s->name ));
	s->cvar = ctx->kind == 0;

	if( ctx->kind == 0 )
		Q_snprintf( s->info, sizeof( s->info ), "\"%s\"", value ? (const char *)value : "" );
	else if( desc )
		Q_strncpy( s->info, (const char *)desc, sizeof( s->info ));
	else Q_snprintf( s->info, sizeof( s->info ), "alias: %s", value ? (const char *)value : "" );
}

static int Con_SuggCompare( const void *a, const void *b )
{
	return Q_stricmp( ((const con_sugg_t *)a)->name, ((const con_sugg_t *)b)->name );
}

static void Con_UpdateSuggestions( void )
{
	const char *s = con.input.buffer;
	con_suggctx_t ctx;

	con_sugg_count = 0;
	con_sugg_sel = -1;

	while( *s == '\\' || *s == '/' )
		s++;

	// only complete the first word, arguments are handled by the old completion on tab
	if( !*s || Q_strchr( s, ' ' ) || Q_strchr( s, '\t' ))
		return;

	ctx.prefix = s;
	ctx.len = Q_strlen( s );
	ctx.count = 0;
	ctx.kind = 0;
	Cvar_LookupVars( 0, NULL, &ctx, Con_SuggCallback );
	ctx.kind = 1;
	Cmd_LookupCmds( NULL, &ctx, Con_SuggCallback );

	con_sugg_count = ctx.count;
	qsort( con_sugg, con_sugg_count, sizeof( con_sugg[0] ), Con_SuggCompare );
}

static void Con_SuggAccept( int idx )
{
	char buf[MAX_STRING];

	if( idx < 0 || idx >= con_sugg_count )
		return;

	Q_snprintf( buf, sizeof( buf ), "%s ", con_sugg[idx].name );
	Field_Set( &con.input, buf );
	Field_GoTo( &con.input, Q_strlen( buf ));
	con_sugg_count = 0;
	con_sugg_sel = -1;
}

static void Con_SuggTab( void )
{
	const char *typed = con.input.buffer;
	int common, typedlen;

	if( con_sugg_sel >= 0 )
	{
		Con_SuggAccept( con_sugg_sel );
		return;
	}

	if( con_sugg_count == 1 )
	{
		Con_SuggAccept( 0 );
		return;
	}

	// first tab completes the part all matches have in common
	while( *typed == '\\' || *typed == '/' )
		typed++;
	typedlen = Q_strlen( typed );

	common = Q_strlen( con_sugg[0].name );
	for( int i = 1; i < con_sugg_count && common > 0; i++ )
	{
		while( common > 0 && Q_strnicmp( con_sugg[0].name, con_sugg[i].name, common ))
			common--;
	}

	if( common > typedlen )
	{
		char buf[MAX_STRING];

		Q_strncpy( buf, con_sugg[0].name, Q_min( common + 1, (int)sizeof( buf )));
		Field_Set( &con.input, buf );
		Field_GoTo( &con.input, Q_strlen( buf ));
		Con_UpdateSuggestions();
		return;
	}

	// nothing more to complete, start walking the list
	con_sugg_sel = 0;
}

/*
=============================================================================

MOUSE / KEYBOARD

=============================================================================
*/
static void Con_DragUpdate( int x, int y )
{
	wrect_t safe;
	int cw = 8, ch = 16;

	if( !Key_IsDown( K_MOUSE1 ))
	{
		con.drag.mode = 0;
		return;
	}

	Con_GetSafeArea( refState.height, &safe );

	if( con.curFont )
	{
		cw = Q_max( con.curFont->charWidths['O'], 4 );
		ch = con.curFont->charHeight;
	}

	int minw = cw * 72, minh = ch * 14;
	int dx = x - con.drag.mx, dy = y - con.drag.my;
	int l = con.drag.start.left, t = con.drag.start.top;
	int r = con.drag.start.right, b = con.drag.start.bottom;

	if( FBitSet( con.drag.mode, CON_DRAG_MOVE ))
	{
		int w = r - l, h = b - t;

		l = bound( safe.left, l + dx, safe.right - w );
		t = bound( safe.top, t + dy, safe.bottom - h );
		r = l + w;
		b = t + h;
	}
	else
	{
		if( FBitSet( con.drag.mode, CON_DRAG_L )) l = bound( safe.left, l + dx, r - minw );
		if( FBitSet( con.drag.mode, CON_DRAG_R )) r = bound( l + minw, r + dx, safe.right );
		if( FBitSet( con.drag.mode, CON_DRAG_T )) t = bound( safe.top, t + dy, b - minh );
		if( FBitSet( con.drag.mode, CON_DRAG_B )) b = bound( t + minh, b + dy, safe.bottom );
	}

	Cvar_DirectSetValue( &con_px, (float)l / refState.width );
	Cvar_DirectSetValue( &con_py, (float)t / refState.height );
	Cvar_DirectSetValue( &con_pw, (float)( r - l ) / refState.width );
	Cvar_DirectSetValue( &con_ph, (float)( b - t ) / refState.height );
}

static void Con_MouseClickPanel( void )
{
	const con_layout_t *L = &con.lay;
	int x = con.mouse_x, y = con.mouse_y;
	int mode = 0;

	if( !con.curFont )
		return;

	// the suggestion list is on top of everything
	if( con_sugg_count > 0 && con.sugg_rows > 0 && Con_PointIn( &con.sugg_box, x, y ))
	{
		int row = ( y - con.sugg_box.top - 2 ) / Q_max( con.sugg_rowh, 1 );

		if( row >= 0 && row < con.sugg_rows )
			Con_SuggAccept( con.sugg_first + row );
		return;
	}

	// the demo panel under the console
	if( Con_DemoPanelClick( x, y ))
		return;

	// outside of the window
	if( x < L->panel.left - 3 || x > L->panel.right + 3 || y < L->panel.top - 3 || y > L->panel.bottom + 3 )
	{
		con.filter_focus = false;
		Con_ClearSelection();
		return;
	}

	// edges and corners resize the window
	if( x < L->panel.left + CON_GRIP ) mode |= CON_DRAG_L;
	else if( x > L->panel.right - CON_GRIP ) mode |= CON_DRAG_R;
	if( y < L->panel.top + CON_GRIP ) mode |= CON_DRAG_T;
	else if( y > L->panel.bottom - CON_GRIP ) mode |= CON_DRAG_B;

	if( mode )
	{
		con.drag.mode = mode;
		con.drag.mx = x;
		con.drag.my = y;
		Con_PanelRect( &con.drag.start );
		return;
	}

	// toolbar buttons
	for( int i = 0; i < CON_BUTTON_COUNT; i++ )
	{
		if( !Con_PointIn( &con.buttons[i], x, y ))
			continue;

		con.filter_focus = false;

		switch( i )
		{
		case CON_BUTTON_SELECT_ALL:
			Con_SelectAll();
			break;
		case CON_BUTTON_COPY:
			Con_CopySelection();
			break;
		case CON_BUTTON_PASTE:
			Field_Paste( &con.input );
			Con_InputCompletion();
			break;
		case CON_BUTTON_CLEAR:
			Con_Clear_f();
			break;
		default:
			con.levelmask ^= 1 << ( i - CON_BUTTON_LVL_INFO );
			con.backscroll = 0;
			Con_ClearSelection();
			break;
		}

		return;
	}

	// filter box
	if( Con_PointIn( &L->filter, x, y ))
	{
		con.filter_focus = true;
		return;
	}

	con.filter_focus = false;

	// title bar moves the window
	if( Con_PointIn( &L->title, x, y ))
	{
		con.drag.mode = CON_DRAG_MOVE;
		con.drag.mx = x;
		con.drag.my = y;
		Con_PanelRect( &con.drag.start );
		return;
	}

	// text selection
	Con_ClearSelection();

	if( Con_PointIn( &L->log, x, y ) && Con_TextAt( x, y, &con.sel.anchor_line, &con.sel.anchor_offset ))
	{
		con.sel.caret_line = con.sel.anchor_line;
		con.sel.caret_offset = con.sel.anchor_offset;
		con.sel.dragging = true;
	}
}

/*
================
Con_PanelKey

Returns true if the key was consumed, otherwise the old handler runs
================
*/
static qboolean Con_PanelKey( int key )
{
	int pagelines = 8;

	if( con.curFont )
		pagelines = Q_max( 2, ( con.lay.log.bottom - con.lay.log.top ) / Q_max( con.curFont->charHeight, 1 ) - 2 );

	if( key == K_MOUSE1 )
		return false;

	if( key == 'f' && Key_IsDown( K_CTRL ))
	{
		con.filter_focus = true;
		return true;
	}

	if( key == K_PGUP )
	{
		Con_PageUp( pagelines );
		return true;
	}

	if( key == K_PGDN )
	{
		Con_PageDown( pagelines );
		return true;
	}

	if( con.filter_focus )
	{
		if( key == K_MWHEELUP || key == K_MWHEELDOWN )
			return false;

		if( key == K_ESCAPE || key == K_ENTER || key == K_KP_ENTER || key == K_TAB )
		{
			con.filter_focus = false;
			return true;
		}

		Field_KeyDownEvent( &con.filter, key );
		con.backscroll = 0;
		return true;
	}

	if( con_sugg_count > 0 )
	{
		if( key == K_ESCAPE )
		{
			con_sugg_count = 0;
			con_sugg_sel = -1;
			return true;
		}

		if( key == K_TAB )
		{
			Con_SuggTab();
			return true;
		}

		if( key == K_DOWNARROW )
		{
			con_sugg_sel = ( con_sugg_sel + 1 ) % con_sugg_count;
			return true;
		}

		if( key == K_UPARROW )
		{
			con_sugg_sel = con_sugg_sel <= 0 ? con_sugg_count - 1 : con_sugg_sel - 1;
			return true;
		}

		if(( key == K_ENTER || key == K_KP_ENTER ) && con_sugg_sel >= 0 )
		{
			Con_SuggAccept( con_sugg_sel );
			return true;
		}
	}

	return false;
}

/*
=============================================================================

DRAWING

=============================================================================
*/
/*
=============================================================================

DEMO PANEL

a second window under the console, shown while a demo is playing.
every button just runs a command from cl_demo.c, so the console shows the output
immediate mode: the same layout code runs twice, once to measure and once to draw

=============================================================================
*/
#define DP_MAXWIDGETS	96

enum
{
	DPW_BUTTON,
	DPW_SLIDER,
	DPW_SEEK,
};

typedef struct
{
	wrect_t	r;
	int	type;
	char	cmd[64];	// button: command line, slider: cvar name
	float	min, max, step;
} dpwidget_t;

static struct
{
	dpwidget_t	w[DP_MAXWIDGETS];
	int		count;
	int		drag;		// widget being dragged, -1 = none
	int		tab;		// 0 playback, 1 camera, 2 render, 3 players
	float		seekfrac;
	wrect_t		box;
	qboolean	visible;
	demopanel_state_t st;

	// layout
	qboolean	draw;		// false = measuring pass
	qboolean	started;
	int		ox, oy;		// panel origin (second pass)
	int		left, right;
	int		cx, cy;
	int		rowh, pad, ch, cw, labw;
	char		hint[96];
} dp = { .drag = -1 };

static int DP_TextWidth( const char *s )
{
	int w = 0;

	CL_DrawStringLen( con.curFont, s, &w, NULL, 0 );
	return w;
}

static void DP_Text( int x, int y, const char *s, const byte *color, int a )
{
	rgba_t c;

	c[0] = color[0];
	c[1] = color[1];
	c[2] = color[2];
	c[3] = bound( 0, a, 255 );
	CL_DrawString( x, y, s, c, con.curFont, 0 );
}

static void DP_Row( const char *label )
{
	if( dp.started )
		dp.cy += dp.rowh + 2;

	dp.started = true;
	dp.cx = dp.left + dp.labw;

	if( dp.draw )
		DP_Text( dp.ox + dp.left, dp.oy + dp.cy + 4, label, con.lvlcolor[CON_LVL_INFO], 120 );
}

static void DP_Wrap( int width )
{
	if( dp.cx + width > dp.right && dp.cx > dp.left + dp.labw )
	{
		dp.cy += dp.rowh + 2;
		dp.cx = dp.left + dp.labw;
	}
}

static dpwidget_t *DP_AddWidget( const wrect_t *r, int type, const char *cmd )
{
	dpwidget_t *w;

	if( dp.count >= DP_MAXWIDGETS )
		return NULL;

	w = &dp.w[dp.count++];
	w->r = *r;
	w->type = type;
	w->min = w->max = w->step = 0.0f;
	Q_strncpy( w->cmd, cmd, sizeof( w->cmd ));

	return w;
}

static void DP_Button( const char *label, const char *cmd, qboolean active )
{
	int w = DP_TextWidth( label ) + dp.pad * 2;
	wrect_t r;

	DP_Wrap( w );
	Con_SetRect( &r, dp.ox + dp.cx, dp.oy + dp.cy + 2, dp.ox + dp.cx + w, dp.oy + dp.cy + dp.rowh - 2 );

	if( dp.draw )
	{
		qboolean hot = Con_PointIn( &r, con.mouse_x, con.mouse_y );
		rgba_t dim = { 150, 156, 168, 255 };

		if( active )
		{
			Con_Fill( r.left, r.top, w, r.bottom - r.top, con.accent, hot ? 130 : 95 );
			DP_Text( r.left + dp.pad, r.top + ( r.bottom - r.top - dp.ch ) / 2, label, con.lvlcolor[CON_LVL_INFO], 255 );
		}
		else
		{
			Con_Fill( r.left, r.top, w, r.bottom - r.top, con.lvlcolor[CON_LVL_INFO], hot ? 46 : 18 );
			DP_Text( r.left + dp.pad, r.top + ( r.bottom - r.top - dp.ch ) / 2, label, hot ? con.lvlcolor[CON_LVL_INFO] : dim, 255 );
		}

		if( hot && cmd[0] != '@' ) Q_strncpy( dp.hint, cmd, sizeof( dp.hint ));
		DP_AddWidget( &r, DPW_BUTTON, cmd );
	}

	dp.cx += w + 4;
}

static void DP_Slider( const char *label, const char *cvar, float min, float max, float step )
{
	int w = dp.cw * 26;
	wrect_t r;

	DP_Wrap( w );
	Con_SetRect( &r, dp.ox + dp.cx, dp.oy + dp.cy + 2, dp.ox + dp.cx + w, dp.oy + dp.cy + dp.rowh - 2 );

	if( dp.draw )
	{
		float v = CL_DemoCvarGet( cvar );
		float frac = max > min ? bound( 0.0f, ( v - min ) / ( max - min ), 1.0f ) : 0.0f;
		qboolean hot = Con_PointIn( &r, con.mouse_x, con.mouse_y );
		dpwidget_t *wd;

		Con_Fill( r.left, r.top, w, r.bottom - r.top, con.lvlcolor[CON_LVL_INFO], hot ? 46 : 22 );
		Con_Fill( r.left, r.top, (int)( w * frac ), r.bottom - r.top, con.accent, 90 );
		DP_Text( r.left + dp.pad, r.top + ( r.bottom - r.top - dp.ch ) / 2, va( "%s %g", label, v ), con.lvlcolor[CON_LVL_INFO], 255 );

		if( hot ) Q_snprintf( dp.hint, sizeof( dp.hint ), "%s (drag)", cvar );

		wd = DP_AddWidget( &r, DPW_SLIDER, cvar );
		if( wd )
		{
			wd->min = min;
			wd->max = max;
			wd->step = step;
		}
	}

	dp.cx += w + 4;
}

static void DP_SeekBar( void )
{
	const demopanel_state_t *s = &dp.st;
	int w = dp.right - dp.cx;
	wrect_t r;

	Con_SetRect( &r, dp.ox + dp.cx, dp.oy + dp.cy + 2, dp.ox + dp.cx + w, dp.oy + dp.cy + dp.rowh - 2 );

	if( dp.draw )
	{
		qboolean dragging = dp.drag >= 0 && dp.w[dp.drag].type == DPW_SEEK;
		float len = Q_max( s->length, 0.001f );
		float t = dragging ? dp.seekfrac * len : s->time;
		float frac = bound( 0.0f, t / len, 1.0f );
		qboolean hot = Con_PointIn( &r, con.mouse_x, con.mouse_y );
		rgba_t yellow = { 255, 220, 80, 255 };

		Con_Fill( r.left, r.top, w, r.bottom - r.top, con.lvlcolor[CON_LVL_INFO], hot ? 46 : 22 );
		Con_Fill( r.left, r.top, (int)( w * frac ), r.bottom - r.top, con.accent, dragging ? 140 : 90 );

		if( s->loop_b > s->loop_a )
		{
			int ax = r.left + (int)( w * bound( 0.0f, s->loop_a / len, 1.0f ));
			int bx = r.left + (int)( w * bound( 0.0f, s->loop_b / len, 1.0f ));

			Con_Fill( ax, r.top, bx - ax, 2, yellow, s->loop ? 230 : 110 );
			Con_Fill( ax, r.top, 1, r.bottom - r.top, yellow, 200 );
			Con_Fill( bx, r.top, 1, r.bottom - r.top, yellow, 200 );
		}

		DP_Text( r.left + dp.pad, r.top + ( r.bottom - r.top - dp.ch ) / 2,
			va( "%.1f / %.1f s%s", t, s->length, dragging ? "  (release to seek)" : "" ), con.lvlcolor[CON_LVL_INFO], 255 );

		if( hot ) Q_strncpy( dp.hint, "demo_seek <time>  (click or drag the bar)", sizeof( dp.hint ));
		DP_AddWidget( &r, DPW_SEEK, "demo_seek" );
	}

	dp.cx += w + 4;
}

static float con_bgalpha_saved = 0.94f;

/*
con_clearbg   toggle a fully transparent console background (and its tinted bars)
*/
static void Con_ClearBg_f( void )
{
	if( con_bgalpha.value > 0.001f )
	{
		con_bgalpha_saved = con_bgalpha.value;
		Cvar_DirectSetValue( &con_bgalpha, 0.0f );
		Con_Printf( "console background: transparent\n" );
	}
	else
	{
		Cvar_DirectSetValue( &con_bgalpha, con_bgalpha_saved > 0.05f ? con_bgalpha_saved : 0.94f );
		Con_Printf( "console background: opaque (%.2f)\n", con_bgalpha.value );
	}
}

static void DP_Palette( const char *cvar )
{
	static const struct { const char *name, *rgb; } colors[] =
	{
		{ "Green", "0 255 0" }, { "Red", "255 0 0" }, { "Blue", "60 120 255" }, { "Yellow", "255 220 0" },
		{ "Cyan", "0 255 255" }, { "Magenta", "255 0 255" }, { "White", "255 255 255" },
	};

	for( int i = 0; i < 7; i++ )
		DP_Button( colors[i].name, va( "demo_set %s \"%s\"", cvar, colors[i].rgb ), CL_DemoCvarIs( cvar, colors[i].rgb ));
}

static void DP_ValueButton( const char *label, const char *cvar, float value )
{
	DP_Button( label, va( "demo_set %s %g", cvar, value ), fabsf( CL_DemoCvarGet( cvar ) - value ) < 0.01f );
}

static void DP_TabPlayback( const demopanel_state_t *s )
{
	static const float speeds[] = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f };

	DP_Row( "Playback" );
	DP_Button( s->paused ? "Play" : "Pause", "demo_pause", s->paused );
	DP_Button( "Step 1", "demo_step 1", false );
	DP_Button( "Step 5", "demo_step 5", false );
	DP_Button( "-30s", "demo_skip -30", false );
	DP_Button( "-10s", "demo_skip -10", false );
	DP_Button( "+10s", "demo_skip 10", false );
	DP_Button( "+30s", "demo_skip 30", false );

	DP_Row( "Speed" );
	for( int i = 0; i < 6; i++ )
		DP_Button( va( "%gx", speeds[i] ), va( "demo_speed %g", speeds[i] ), fabsf( s->speed - speeds[i] ) < 0.01f );

	DP_Row( "Time" );
	DP_SeekBar();

	DP_Row( "Loop A-B" );
	DP_Button( "Set A", "demo_loop a", false );
	DP_Button( "Set B", "demo_loop b", false );
	DP_Button( "Loop", "demo_loop", s->loop );
	if( dp.draw )
		DP_Text( dp.ox + dp.cx + dp.pad, dp.oy + dp.cy + 4, va( "A %.1f   B %.1f", s->loop_a, s->loop_b ), con.lvlcolor[CON_LVL_INFO], 140 );
	dp.cx += dp.cw * 22;
}

static void DP_TabCamera( const demopanel_state_t *s )
{
	static const char *const camnames[] = { "POV", "Free", "Tripod", "Third", "Chase" };
	static const char *const camcmds[] = { "demo_pov", "demo_free", "demo_tripod", "demo_third", "demo_chase" };

	DP_Row( "Camera" );
	for( int i = 0; i < 5; i++ )
		DP_Button( camnames[i], camcmds[i], s->mode == i );

	DP_Row( "Target" );
	DP_Button( "Target <", "demo_target prev", false );
	DP_Button( "Me", "demo_target me", false );
	DP_Button( "Target >", "demo_target next", false );
	if( dp.draw )
		DP_Text( dp.ox + dp.cx + dp.pad, dp.oy + dp.cy + 4, va( "entity %i", s->target ), con.lvlcolor[CON_LVL_INFO], 140 );
	dp.cx += dp.cw * 12;

	DP_Row( "Camera set." );
	DP_Slider( "free speed", "demo_freespeed", 50.0f, 2000.0f, 10.0f );
	DP_Slider( "fov (0=rec)", "demo_camfov", 0.0f, 150.0f, 1.0f );
	DP_Slider( "distance", "demo_camdist", 30.0f, 500.0f, 5.0f );
	DP_Slider( "roll", "demo_camroll", -180.0f, 180.0f, 1.0f );

	DP_Row( "Cam path" );
	DP_Button( "Add key", "path_add", false );
	DP_Button( "Remove key", "path_remove", false );
	DP_Button( "Clear", "path_clear", false );
	DP_Button( "List", "path_list", false );
	DP_Button( "Play", "path_play", s->path_play );
	DP_Button( "Play (seek first)", "path_play seek", false );
	DP_Button( "Stop", "path_stop", false );
	DP_Button( "Save", "path_save", false );
	DP_Button( "Load", "path_load", false );
	if( dp.draw )
		DP_Text( dp.ox + dp.cx + dp.pad, dp.oy + dp.cy + 4, va( "%i keys", s->numkeys ), con.lvlcolor[CON_LVL_INFO], 140 );
	dp.cx += dp.cw * 8;

	DP_Row( "Route" );
	DP_Button( "Trail", "demo_toggle demo_trail", CL_DemoCvarGet( "demo_trail" ) != 0.0f );
	DP_Button( "Scan route", "demo_scan", s->scan_busy );
	DP_Button( "Cancel scan", "demo_scan cancel", false );
	DP_Button( "Show route", "demo_toggle demo_route", CL_DemoCvarGet( "demo_route" ) != 0.0f );
	DP_Button( "Show path", "demo_toggle demo_pathshow", CL_DemoCvarGet( "demo_pathshow" ) != 0.0f );
	if( dp.draw && s->scan_count > 0 )
		DP_Text( dp.ox + dp.cx + dp.pad, dp.oy + dp.cy + 4, va( "%i route points", s->scan_count ), con.lvlcolor[CON_LVL_INFO], 140 );
	dp.cx += dp.cw * 18;
}

static void DP_TabRender( const demopanel_state_t *s )
{
	DP_Row( "Entities" );
	DP_Button( "All", "demo_ents 0", CL_DemoCvarGet( "demo_entmode" ) == 0.0f );
	DP_Button( "Players", "demo_ents 1", CL_DemoCvarGet( "demo_entmode" ) == 1.0f );
	DP_Button( "Target only", "demo_ents 2", CL_DemoCvarGet( "demo_entmode" ) == 2.0f );
	DP_Button( "Radius", "demo_ents 3", CL_DemoCvarGet( "demo_entmode" ) == 3.0f );
	DP_Button( "Players + radius", "demo_ents 4", CL_DemoCvarGet( "demo_entmode" ) == 4.0f );
	DP_Button( "None", "demo_ents 5", CL_DemoCvarGet( "demo_entmode" ) == 5.0f );
	DP_Slider( "radius", "demo_radius", 64.0f, 4096.0f, 32.0f );

	DP_Row( "Map" );
	DP_Button( "Hide map", "demo_toggle r_demo_noworld", CL_DemoCvarGet( "r_demo_noworld" ) != 0.0f );
	DP_Button( "Clip map to box", "demo_toggle r_demo_clip", CL_DemoCvarGet( "r_demo_clip" ) != 0.0f );
	DP_Slider( "box size", "r_demo_clipradius", 64.0f, 4096.0f, 32.0f );

	DP_Row( "Backdrop" );
	DP_Button( "Black", "demo_set r_demo_bgcolor \"0 0 0\"", CL_DemoCvarIs( "r_demo_bgcolor", "0 0 0" ));
	DP_Button( "Green", "demo_set r_demo_bgcolor \"0 255 0\"", CL_DemoCvarIs( "r_demo_bgcolor", "0 255 0" ));
	DP_Button( "Blue", "demo_set r_demo_bgcolor \"0 0 255\"", CL_DemoCvarIs( "r_demo_bgcolor", "0 0 255" ));
	DP_Button( "White", "demo_set r_demo_bgcolor \"255 255 255\"", CL_DemoCvarIs( "r_demo_bgcolor", "255 255 255" ));
	DP_Button( "Gray", "demo_set r_demo_bgcolor \"128 128 128\"", CL_DemoCvarIs( "r_demo_bgcolor", "128 128 128" ));

	DP_Row( "Screen" );
	DP_Button( "Wireframe", "demo_toggle gl_wireframe", CL_DemoCvarGet( "gl_wireframe" ) != 0.0f );
	DP_Button( "Depth view", "demo_toggle r_demo_depthview", CL_DemoCvarGet( "r_demo_depthview" ) != 0.0f );
	DP_Slider( "depth range", "r_demo_depthmax", 256.0f, 8192.0f, 64.0f );

	DP_Row( "Grade" );
	DP_Slider( "brightness", "r_demo_bright", -0.5f, 0.5f, 0.01f );
	DP_Slider( "contrast", "r_demo_contrast", 0.5f, 2.0f, 0.01f );
	DP_Slider( "saturation", "r_demo_sat", 0.0f, 2.0f, 0.01f );

	DP_Row( "Filter" );
	DP_Button( "None", "demo_set r_demo_tint \"255 255 255\"", CL_DemoCvarIs( "r_demo_tint", "255 255 255" ));
	DP_Button( "Warm", "demo_set r_demo_tint \"255 225 190\"", CL_DemoCvarIs( "r_demo_tint", "255 225 190" ));
	DP_Button( "Cool", "demo_set r_demo_tint \"190 220 255\"", CL_DemoCvarIs( "r_demo_tint", "190 220 255" ));
	DP_Button( "Green", "demo_set r_demo_tint \"190 255 200\"", CL_DemoCvarIs( "r_demo_tint", "190 255 200" ));
	DP_Button( "Red", "demo_set r_demo_tint \"255 170 170\"", CL_DemoCvarIs( "r_demo_tint", "255 170 170" ));
	DP_Button( "Blue", "demo_set r_demo_tint \"170 190 255\"", CL_DemoCvarIs( "r_demo_tint", "170 190 255" ));

	DP_Row( "Lens" );
	DP_Slider( "depth of field", "r_demo_dof", 0.0f, 3.0f, 0.05f );
	DP_Slider( "focus dist", "r_demo_dofdist", 32.0f, 3000.0f, 10.0f );
	DP_Slider( "focus range", "r_demo_dofrange", 32.0f, 2000.0f, 10.0f );
	DP_Slider( "motion blur", "r_demo_mblur", 0.0f, 0.95f, 0.01f );

	DP_Row( "Clean feed" );
	DP_Button( "Hide HUD", "demo_toggle demo_hidehud", CL_DemoCvarGet( "demo_hidehud" ) != 0.0f );
	DP_Button( "Hide weapon", "demo_toggle demo_hideviewmodel", CL_DemoCvarGet( "demo_hideviewmodel" ) != 0.0f );
	DP_Button( "All clean", "demo_clean", false );
	DP_Button( "Clear console bg", "con_clearbg", con_bgalpha.value <= 0.001f );
	DP_Button( "Info", "demo_info", false );
	DP_Button( "Reset all effects", "demo_fxreset", false );
}

static void DP_TabPlayers( const demopanel_state_t *s )
{
	DP_Row( "Show" );
	DP_Button( "All entities", "demo_ents 0", CL_DemoCvarGet( "demo_entmode" ) == 0.0f );
	DP_Button( "Only players", "demo_ents 1", CL_DemoCvarGet( "demo_entmode" ) == 1.0f );
	DP_Button( "Only target", "demo_ents 2", CL_DemoCvarGet( "demo_entmode" ) == 2.0f );
	DP_Button( "Target <", "demo_target prev", false );
	DP_Button( "Me", "demo_target me", false );
	DP_Button( "Target >", "demo_target next", false );
	if( dp.draw )
		DP_Text( dp.ox + dp.cx + dp.pad, dp.oy + dp.cy + 4, va( "entity %i", s->target ), con.lvlcolor[CON_LVL_INFO], 140 );
	dp.cx += dp.cw * 12;

	DP_Row( "Look" );
	DP_ValueButton( "Normal", "r_demo_pmode", 0.0f );
	DP_ValueButton( "Solid color", "r_demo_pmode", 1.0f );
	DP_ValueButton( "Shaded color", "r_demo_pmode", 2.0f );
	DP_ValueButton( "Wireframe", "r_demo_pmode", 3.0f );

	DP_Row( "Skin" );
	DP_ValueButton( "Original", "r_demo_pmaterial", 0.0f );
	DP_ValueButton( "White", "r_demo_pmaterial", 1.0f );
	DP_ValueButton( "Gray", "r_demo_pmaterial", 2.0f );
	DP_ValueButton( "Black", "r_demo_pmaterial", 3.0f );
	DP_ValueButton( "Checker", "r_demo_pmaterial", 4.0f );

	DP_Row( "Effects" );
	DP_Button( "Through walls", "demo_toggle r_demo_pthrough", CL_DemoCvarGet( "r_demo_pthrough" ) != 0.0f );
	DP_Button( "Outline", "demo_toggle r_demo_poutline", CL_DemoCvarGet( "r_demo_poutline" ) != 0.0f );
	DP_Slider( "glow", "r_demo_pglow", 0.0f, 255.0f, 5.0f );
	DP_Slider( "outline width", "r_demo_poutwidth", 1.0f, 8.0f, 0.5f );

	DP_Row( "Color" );
	DP_Palette( "r_demo_pcolor" );
	DP_Row( "Behind walls" );
	DP_Palette( "r_demo_phidden" );
	DP_Row( "Glow color" );
	DP_Palette( "r_demo_pglowcolor" );
	DP_Row( "Outline color" );
	DP_Palette( "r_demo_poutcolor" );

	DP_Row( "Reset" );
	DP_Button( "Reset all effects", "demo_fxreset", false );
}

static void DP_Build( void )
{
	static const char *const tabs[] = { "Playback", "Camera", "Render", "Players" };
	const demopanel_state_t *s = &dp.st;

	DP_Row( "Panel" );
	for( int i = 0; i < 4; i++ )
		DP_Button( tabs[i], va( "@tab %i", i ), dp.tab == i );

	switch( dp.tab )
	{
	case 1: DP_TabCamera( s ); break;
	case 2: DP_TabRender( s ); break;
	case 3: DP_TabPlayers( s ); break;
	default: DP_TabPlayback( s ); break;
	}
}

static void Con_DrawDemoPanel( void )
{
	const con_layout_t *L = &con.lay;
	const demopanel_state_t *s = &dp.st;
	int width, height, a;
	rgba_t c;

	dp.visible = false;

	if( !Con_NewStyle( ) || !con.curFont || cls.key_dest != key_console || !CL_DemoPanelState( &dp.st ))
	{
		dp.count = 0;
		dp.drag = -1;
		return;
	}

	// the mouse button was released: finish a seek or a slider drag
	if( dp.drag >= 0 && !Key_IsDown( K_MOUSE1 ))
	{
		if( dp.drag < dp.count && dp.w[dp.drag].type == DPW_SEEK )
			Cbuf_AddText( va( "demo_seek %.2f\n", dp.seekfrac * s->length ));

		dp.drag = -1;
	}

	dp.visible = true;
	dp.ch = con.curFont->charHeight;
	dp.pad = con.curFont->charWidths[' '];
	dp.cw = Q_max( con.curFont->charWidths['O'] - 1, 1 );
	dp.rowh = dp.ch + 8;
	dp.labw = dp.cw * 12;
	width = L->panel.right - L->panel.left;

	// pass 1: measure
	dp.draw = false;
	dp.started = false;
	dp.ox = dp.oy = 0;
	dp.left = dp.pad;
	dp.right = width - dp.pad;
	dp.cx = dp.left;
	dp.cy = dp.rowh + 4;
	DP_Build();
	height = dp.cy + dp.rowh + 4 + dp.rowh;	// last row + hint line

	Con_SetRect( &dp.box, L->panel.left, L->panel.bottom + 4, L->panel.right, 0 );
	if( dp.box.top + height > refState.height - 2 )
		dp.box.top = Q_max( refState.height - 2 - height, 0 );
	dp.box.bottom = dp.box.top + height;

	// window
	a = bound( 0, (int)( con_bgalpha.value * 255.0f ), 255 );
	Con_Fill( dp.box.left, dp.box.top, width, height, con.bgcolor, a );
	Con_ShiftColor( c, con.bgcolor, 16 );
	Con_Fill( dp.box.left, dp.box.top, width, dp.rowh, c, a ? Q_min( 255, a + 24 ) : 0 );
	Con_Fill( dp.box.left, dp.box.top + dp.rowh - 1, width, 1, con.accent, 220 );
	Con_Fill( dp.box.left, dp.box.top, width, 1, con.accent, 110 );
	Con_Fill( dp.box.left, dp.box.bottom - 1, width, 1, con.accent, 110 );
	Con_Fill( dp.box.left, dp.box.top, 1, height, con.accent, 110 );
	Con_Fill( dp.box.right - 1, dp.box.top, 1, height, con.accent, 110 );

	DP_Text( dp.box.left + dp.pad * 2, dp.box.top + 4, "Demo tools", con.accent, 255 );
	{
		const char *status = va( "%.1f / %.1f s   %s   x%g%s", s->time, s->length, s->paused ? "PAUSED" : "playing",
			s->speed, s->seeking ? "   seeking..." : "" );

		DP_Text( dp.box.right - DP_TextWidth( status ) - dp.pad * 2, dp.box.top + 4, status, con.lvlcolor[CON_LVL_INFO], 200 );
	}

	// pass 2: draw and collect the clickable rects
	dp.draw = true;
	dp.started = false;
	dp.count = 0;
	dp.hint[0] = '\0';
	dp.ox = dp.box.left;
	dp.oy = dp.box.top;
	dp.cx = dp.left;
	dp.cy = dp.rowh + 4;
	DP_Build();

	// hint line
	{
		rgba_t dim = { 150, 156, 168, 255 };
		int y = dp.box.bottom - dp.rowh;

		Con_Fill( dp.box.left + 1, y - 1, width - 2, 1, con.accent, 60 );

		if( dp.hint[0] )
			DP_Text( dp.box.left + dp.pad * 2, y + 4, va( "> %s", dp.hint ), con.lvlcolor[CON_LVL_CMD], 255 );
		else DP_Text( dp.box.left + dp.pad * 2, y + 4, "Buttons run console commands, the result is printed in the console above", dim, 200 );
	}

	ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
}

static void Con_DemoPanelDrag( int x, int y )
{
	dpwidget_t *w;
	float frac, v;

	if( !dp.visible || dp.drag < 0 || dp.drag >= dp.count )
		return;

	if( !Key_IsDown( K_MOUSE1 ))
		return; // released, finished in the draw function

	w = &dp.w[dp.drag];
	frac = bound( 0.0f, (float)( x - w->r.left ) / (float)Q_max( w->r.right - w->r.left, 1 ), 1.0f );

	if( w->type == DPW_SEEK )
	{
		dp.seekfrac = frac;
	}
	else if( w->type == DPW_SLIDER )
	{
		v = w->min + frac * ( w->max - w->min );

		if( w->step > 0.0f )
			v = floorf( v / w->step + 0.5f ) * w->step;

		CL_DemoCvarSet( w->cmd, v );
	}
}

static qboolean Con_DemoPanelClick( int x, int y )
{
	if( !dp.visible || !Con_PointIn( &dp.box, x, y ))
		return false;

	con.filter_focus = false;

	for( int i = 0; i < dp.count; i++ )
	{
		dpwidget_t *w = &dp.w[i];

		if( !Con_PointIn( &w->r, x, y ))
			continue;

		if( w->type == DPW_BUTTON )
		{
			if( w->cmd[0] == '@' ) dp.tab = bound( 0, Q_atoi( w->cmd + 5 ), 3 );
			else Cbuf_AddText( va( "%s\n", w->cmd ));
		}
		else
		{
			dp.drag = i;
			dp.seekfrac = bound( 0.0f, (float)( x - w->r.left ) / (float)Q_max( w->r.right - w->r.left, 1 ), 1.0f );
			Con_DemoPanelDrag( x, y );
		}

		return true;
	}

	return true; // empty space in the panel: swallow the click
}

static void Con_DrawPanel( int lines )
{
	const int W = refState.width, H = refState.height;
	static const rgba_t black = { 0, 0, 0, 255 };
	rgba_t c, dim;
	wrect_t pr;
	int a, yoff, ch, pad, ty, drawn = 0;
	string curbuild;

	if( lines <= 0 )
		return;

	// menu / loading: draw the console background full screen and darken it
	if( lines >= H )
	{
		ref.dllFuncs.GL_SetRenderMode( kRenderNormal );
		ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
		if( W * 3 / 4 < H )
			ref.dllFuncs.R_DrawStretchPic( 0, lines - H, W, H - W * 3 / 4, 0, 0, 1, 1, R_GetBuiltinTexture( REF_BLACK_TEXTURE ));
		ref.dllFuncs.R_DrawStretchPic( 0, lines - W * 3 / 4, W, W * 3 / 4, 0, 0, 1, 1, con.background );
		Con_Fill( 0, 0, W, H, black, 150 );
	}

	if( !con.curFont || !host.allow_console )
		return;

	ch = con.curFont->charHeight;
	pad = con.curFont->charWidths[' '];

	// slide in from the top
	Con_PanelRect( &pr );
	yoff = lines < pr.bottom ? lines - pr.bottom : 0;
	Con_ComputeLayout( yoff );

	const con_layout_t *L = &con.lay;
	const int pw = L->panel.right - L->panel.left;
	const int ph = L->panel.bottom - L->panel.top;

	a = bound( 0, (int)( con_bgalpha.value * 255.0f ), 255 );

	// window body
	Con_Fill( L->panel.left, L->panel.top, pw, ph, con.bgcolor, a );

	Con_ShiftColor( c, con.bgcolor, 16 );
	Con_Fill( L->title.left, L->title.top, pw, L->title.bottom - L->title.top, c, a ? Q_min( 255, a + 24 ) : 0 );
	Con_ShiftColor( c, con.bgcolor, 6 );
	Con_Fill( L->toolbar.left, L->toolbar.top, pw, L->toolbar.bottom - L->toolbar.top, c, a ? Q_min( 255, a + 8 ) : 0 );
	Con_ShiftColor( c, con.bgcolor, -8 );
	Con_Fill( L->input.left, L->input.top, L->input.right - L->input.left, L->input.bottom - L->input.top, c, a ? Q_min( 255, a + 16 ) : 0 );

	// optional background image behind the log
	if( con.bgimage )
	{
		ref.dllFuncs.GL_SetRenderMode( kRenderTransTexture );
		ref.dllFuncs.Color4ub( 255, 255, 255, bound( 0, (int)( con_bgimagealpha.value * 255.0f ), 255 ));
		ref.dllFuncs.R_DrawStretchPic( L->log.left, L->log.top, L->log.right - L->log.left, L->log.bottom - L->log.top, 0, 0, 1, 1, con.bgimage );
		ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
	}

	// accent line under the title and a thin border
	Con_Fill( L->title.left, L->title.bottom - 1, pw, 1, con.accent, 220 );
	Con_Fill( L->panel.left, L->panel.top, pw, 1, con.accent, 110 );
	Con_Fill( L->panel.left, L->panel.bottom - 1, pw, 1, con.accent, 110 );
	Con_Fill( L->panel.left, L->panel.top, 1, ph, con.accent, 110 );
	Con_Fill( L->panel.right - 1, L->panel.top, 1, ph, con.accent, 110 );

	// title
	ty = L->title.top + 4;
	CL_DrawString( L->title.left + pad * 2, ty, "Console", con.accent, con.curFont, 0 );

	Q_snprintf( curbuild, sizeof( curbuild ), XASH_ENGINE_NAME " %i/" XASH_VERSION " (%s-%s build %i)", PROTOCOL_VERSION, Q_buildos(), Q_buildarch(), Q_buildnum( ));
	{
		int len;

		CL_DrawStringLen( con.curFont, curbuild, &len, NULL, 0 );
		memcpy( dim, con.lvlcolor[CON_LVL_INFO], sizeof( dim ));
		dim[3] = 110;
		CL_DrawString( L->title.right - len - pad * 2, ty, curbuild, dim, con.curFont, 0 );
	}

	// toolbar buttons
	for( int i = 0; i < CON_BUTTON_COUNT; i++ )
	{
		const wrect_t *rc = &con.buttons[i];
		qboolean hot = Con_PointIn( rc, con.mouse_x, con.mouse_y );
		rgba_t color = { 150, 156, 168, 255 };
		int bgalpha = hot ? 46 : 18;
		const byte *bg = color;

		if( i >= CON_BUTTON_LVL_INFO )
		{
			int lvl = i - CON_BUTTON_LVL_INFO;

			if( FBitSet( con.levelmask, 1 << lvl ))
			{
				memcpy( color, con.lvlcolor[lvl], sizeof( color ));
				bg = con.lvlcolor[lvl];
				bgalpha = hot ? 90 : 56;
			}
		}
		else
		{
			memcpy( color, con.lvlcolor[CON_LVL_INFO], sizeof( color ));
			bg = con.lvlcolor[CON_LVL_INFO];

			if( i == CON_BUTTON_COPY && !Con_HasSelection( ))
				color[3] = 90; // nothing to copy
		}

		Con_Fill( rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, bg, bgalpha );
		CL_DrawString( rc->left + pad, rc->top + ( rc->bottom - rc->top - ch ) / 2, con_buttons[i], color, con.curFont, 0 );
	}

	// filter box
	Con_Fill( L->filter.left, L->filter.top, L->filter.right - L->filter.left, L->filter.bottom - L->filter.top, black, 90 );
	if( con.filter_focus )
	{
		Con_Fill( L->filter.left, L->filter.bottom - 1, L->filter.right - L->filter.left, 1, con.accent, 255 );
	}
	ty = L->filter.top + ( L->filter.bottom - L->filter.top - ch ) / 2;
	if( !con.filter.buffer[0] && !con.filter_focus )
	{
		memcpy( dim, con.lvlcolor[CON_LVL_INFO], sizeof( dim ));
		dim[3] = 80;
		CL_DrawString( L->filter.left + pad, ty, "Filter (Ctrl+F)", dim, con.curFont, 0 );
	}
	else Field_DrawInputLine( L->filter.left + pad, ty, &con.filter, 255, con.filter_focus );

	// log
	con.draw_lastline = -1;

	if( CON_LINES_COUNT > 0 )
	{
		int lastline, x, y = L->log.bottom - ch - 2;
		int maxw = ( L->log.right - L->log.left ) - pad * 2;

		Con_LastVisibleLine( &lastline );

		if( con.backscroll )
		{
			Con_Fill( L->log.left, y, L->log.right - L->log.left, ch, con.accent, 40 );
			CL_DrawString( L->log.left + pad, y, "scrolled up - Ctrl+End to jump to the latest line", con.accent, con.curFont, 0 );
			y -= ch;
		}

		con.draw_lastline = lastline;
		con.draw_x = L->log.left + pad;
		con.draw_y = y;
		x = lastline;

		while( 1 )
		{
			int h = Con_DrawConsoleLine( &L->log, y, x, L->log.top, maxw );

			if( h > 0 )
				drawn++;

			y -= h;

			if( x == 0 || y < L->log.top )
				break;
			x--;
		}

		con.draw_firstline = x;
	}

	if( !drawn && ( con.filter.buffer[0] || con.levelmask != CON_LVLMASK_ALL ))
	{
		memcpy( dim, con.lvlcolor[CON_LVL_INFO], sizeof( dim ));
		dim[3] = 110;
		CL_DrawString( L->log.left + pad, L->log.top + ch / 2, "No lines match the current filter", dim, con.curFont, 0 );
	}

	// input row
	ty = L->input.top + ( L->input.bottom - L->input.top - ch ) / 2;
	CL_DrawString( L->input.left + pad, ty, ">", con.accent, con.curFont, 0 );

	if( !con.input.buffer[0] && !con.filter_focus )
	{
		memcpy( dim, con.lvlcolor[CON_LVL_INFO], sizeof( dim ));
		dim[3] = 70;
		CL_DrawString( L->input_x, ty, "Type a command or cvar...", dim, con.curFont, 0 );
	}
	Field_DrawInputLine( L->input_x, ty, &con.input, 255, !con.filter_focus );

	// suggestion list, above the input row
	con.sugg_rows = 0;
	memset( &con.sugg_box, 0, sizeof( con.sugg_box ));

	if( con_sugg_count > 0 && !con.filter_focus )
	{
		int rows = Q_min( con_sugg_count, CON_SUGGROWS );
		int rowh = ch + 2;
		int first = 0, namew = 0, boxw, boxh, more = con_sugg_count > rows;
		wrect_t box;

		if( con_sugg_sel >= 0 )
			first = bound( 0, con_sugg_sel - rows / 2, con_sugg_count - rows );

		for( int i = 0; i < rows; i++ )
		{
			int w;

			CL_DrawStringLen( con.curFont, con_sugg[first + i].name, &w, NULL, 0 );
			namew = Q_max( namew, w );
		}

		boxw = bound( namew + pad * 6, ( L->input.right - L->input_x ) - pad * 2, Q_max( con.curFont->charWidths['O'] * 88, namew + pad * 6 ));
		boxw = Q_min( boxw, pw - pad * 2 );
		boxh = rows * rowh + 4 + ( more ? ch : 0 );

		Con_SetRect( &box, L->input_x - pad, L->input.top - boxh - 1, L->input_x - pad + boxw, L->input.top - 1 );
		con.sugg_box = box;
		con.sugg_first = first;
		con.sugg_rows = rows;
		con.sugg_rowh = rowh;

		Con_ShiftColor( c, con.bgcolor, 22 );
		Con_Fill( box.left, box.top, boxw, boxh, c, 250 );
		Con_Fill( box.left, box.top, boxw, 1, con.accent, 160 );
		Con_Fill( box.left, box.bottom - 1, boxw, 1, con.accent, 160 );
		Con_Fill( box.left, box.top, 1, boxh, con.accent, 160 );
		Con_Fill( box.right - 1, box.top, 1, boxh, con.accent, 160 );

		for( int i = 0; i < rows; i++ )
		{
			const con_sugg_t *s = &con_sugg[first + i];
			int y = box.top + 2 + i * rowh;
			int x = box.left + pad * 2 + namew + pad * 2;
			int avail = box.right - pad - x;
			char info[sizeof( s->info )];
			rgba_t namecolor, infocolor;

			if( first + i == con_sugg_sel )
				Con_Fill( box.left + 1, y, boxw - 2, rowh, con.accent, 90 );

			memcpy( namecolor, con.lvlcolor[CON_LVL_INFO], sizeof( namecolor ));
			CL_DrawString( box.left + pad, y + 1, s->name, namecolor, con.curFont, 0 );

			memcpy( infocolor, s->cvar ? con.lvlcolor[CON_LVL_CMD] : con.lvlcolor[CON_LVL_INFO], sizeof( infocolor ));
			infocolor[3] = s->cvar ? 220 : 110;

			if( avail > pad * 4 )
			{
				Q_strncpy( info, s->info, sizeof( info ));
				if( Con_LineWidth( info, Q_strlen( info )) > avail )
					info[Con_LineOffsetAt( info, avail )] = '\0';
				CL_DrawString( x, y + 1, info, infocolor, con.curFont, 0 );
			}
		}

		if( more )
		{
			memcpy( dim, con.lvlcolor[CON_LVL_INFO], sizeof( dim ));
			dim[3] = 110;
			CL_DrawString( box.left + pad, box.top + 2 + rows * rowh, va( "%i matches - Tab / arrows to browse", con_sugg_count ), dim, con.curFont, 0 );
		}
	}

	Con_DrawDemoPanel();

	SCR_DrawFPS( 4 );
	ref.dllFuncs.Color4ub( 255, 255, 255, 255 );
}

/*
================
Con_DrawSolidConsole

Picks the console style
================
*/
static void Con_DrawSolidConsole( int lines )
{
	if( Con_NewStyle( ))
		Con_DrawPanel( lines );
	else Con_DrawClassicConsole( lines );
}

/*
==================
Con_DrawConsole
==================
*/
void Con_DrawConsole( void )
{
	// never draw console when changelevel in-progress
	if( cls.state != ca_disconnected && ( cls.changelevel || cls.changedemo ))
		return;

	// check for console width changes from a vid mode change
	Con_CheckResize ();

	if( cls.state == ca_connecting || cls.state == ca_connected )
	{
		if( !cl_allow_levelshots.value && !cls.timedemo )
		{
			if( cls.key_dest != key_console && Con_BackgroundMapActive( ))
				con.vislines = con.showlines = 0;
			else con.vislines = con.showlines = refState.height;
		}
		else
		{
			con.showlines = 0;

			if( host_developer.value >= DEV_EXTENDED && !cls.timedemo )
				Con_DrawNotify(); // draw notify lines
		}
	}

	// if disconnected, render console full screen
	switch( cls.state )
	{
	case ca_disconnected:
		if( cls.key_dest != key_menu )
		{
			Con_DrawSolidConsole( refState.height );
			Key_SetKeyDest( key_console );
		}
		break;
	case ca_connecting:
	case ca_connected:
	case ca_validate:
		// force to show console always for -dev 3 and higher
		Con_DrawSolidConsole( con.vislines );
		break;
	case ca_active:
	case ca_cinematic:
		if( Con_BackgroundMapActive( ))
		{
			if( cls.key_dest == key_console )
				Con_DrawSolidConsole( refState.height );
		}
		else
		{
			if( con.vislines )
				Con_DrawSolidConsole( con.vislines );
			else if( cls.state == ca_active && ( cls.key_dest == key_game || cls.key_dest == key_message ) && !cls.timedemo )
				Con_DrawNotify(); // draw notify lines
		}
		break;
	}

	if( !Con_Visible( )) SCR_DrawFPS( 4 );
}

/*
==================
Con_DrawVersion

Used by menu
==================
*/
void Con_DrawVersion( void )
{
	// draws the current build
	byte	*color = g_color_table[7];
	string	curbuild;

	if( !scr_drawversion.value )
		return;

	if( cls.key_dest == key_menu )
	{
		Q_snprintf( curbuild, sizeof( curbuild ),
			"v%i/" XASH_VERSION " (%s-%s build %i)", PROTOCOL_VERSION, Q_buildos(), Q_buildarch(), Q_buildnum( ));
	}
	else
	{
		qboolean draw_version;

		if( CL_IsDevOverviewMode() == 2 || net_graph.value )
			return;

		draw_version = cls.scrshot_action == scrshot_normal
			|| cls.scrshot_action == scrshot_snapshot
			|| host.force_draw_version_time > host.realtime;

		if( !draw_version )
			return;

		Q_snprintf( curbuild, sizeof( curbuild ),
			XASH_ENGINE_NAME " v%i/" XASH_VERSION " (%s-%s build %i)", PROTOCOL_VERSION, Q_buildos(), Q_buildarch(), Q_buildnum( ));
	}

	int stringLen, charH = 0;
	Con_DrawStringLen( curbuild, &stringLen, &charH );
	int start = refState.width - stringLen * 1.05f;
	int height = refState.height - charH * 1.05f;

	Con_DrawString( start, height, curbuild, color );
}

/*
==================
Con_DestHeight

==================
*/
static int Con_DestHeight( void )
{
	if( !host.allow_console || cls.key_dest != key_console )
		return 0; // none visible

	if( cls.state < ca_active || cl.first_frame )
		return refState.height;	// full screen

	if( Con_NewStyle( ))
	{
		wrect_t pr;
		Con_PanelRect( &pr );
		return pr.bottom;
	}

	return refState.height >> 1;	// half screen
}

/*
==================
Con_GetInputRect

Where the currently edited line is drawn, in render coordinates
==================
*/
qboolean Con_GetInputRect( int *x, int *y, int *w, int *h )
{
	if( !con.curFont )
		return false;

	if( cls.key_dest == key_console )
	{
		int lines = Con_DestHeight();

		if( lines <= 0 )
			return false;

		if( Con_NewStyle( ))
		{
			*x = con.lay.input_x;
			*y = con.lay.input.top + 4;
			*w = con.lay.input.right - *x;
			*h = con.curFont->charHeight;
			return true;
		}

		wrect_t safe;
		Con_GetSafeArea( lines, &safe );

		*x = safe.left + con.curFont->charWidths[' '];
		*y = safe.bottom - con.curFont->charHeight * 2;
		*w = safe.right - *x;
		*h = con.curFont->charHeight;
		return true;
	}

	if( cls.key_dest == key_message )
	{
		*x = con.curFont->charWidths[' '];
		*y = 0;

		if( clgame.dllFuncs.pfnChatInputPosition )
		{
			clgame.dllFuncs.pfnChatInputPosition( x, y );
			*h = con.curFont->charHeight;
		}
		else
		{
			// chat line is pushed down by the notify lines drawn above it
			*h = con.curFont->charHeight * ( con.num_times + 1 );
		}

		*w = refState.width - *x;
		return true;
	}

	return false;
}

/*
==================
Con_RunConsole

Scroll it up or down
==================
*/
void Con_RunConsole( void )
{
	Con_SetColor( );
	Con_UpdateStyleCvars( false );

	con.showlines = Con_DestHeight();

	float lines_per_frame = fabs( scr_conspeed.value ) * host.realframetime;

	if( Con_NewStyle( ))
		lines_per_frame *= 3.0f; // panel slides faster than the classic console

	if( con.showlines < con.vislines )
	{
		con.vislines -= lines_per_frame;
		if( con.showlines > con.vislines )
			con.vislines = con.showlines;
	}
	else if( con.showlines > con.vislines )
	{
		con.vislines += lines_per_frame;
		if( con.showlines < con.vislines )
			con.vislines = con.showlines;
	}

	if( FBitSet( con_charset.flags|con_fontscale.flags|con_fontnum.flags|cl_charset.flags|con_oldfont.flags, FCVAR_CHANGED ))
	{
		if( con_fontscale.value < 1.0f )
			Cvar_DirectSet( &con_fontscale, "1" );
		
		// update codepage parameters
		if( !Q_stricmp( con_charset.string, "cp1251" ))
		{
			g_codepage = 1251;
		}
		else if( !Q_stricmp( con_charset.string, "cp1252" ))
		{
			g_codepage = 1252;
		}
		else
		{
			g_codepage = 0;
		}

		cls.accept_utf8 = !Q_stricmp( cl_charset.string, "utf-8" );
		Con_InvalidateFonts();
		Con_LoadConchars();
		ClearBits( con_charset.flags,   FCVAR_CHANGED );
		ClearBits( con_fontnum.flags,   FCVAR_CHANGED );
		ClearBits( con_fontscale.flags, FCVAR_CHANGED );
		ClearBits( cl_charset.flags,    FCVAR_CHANGED );
		ClearBits( con_oldfont.flags,   FCVAR_CHANGED );
	}
}

/*
==============================================================================

CONSOLE INTERFACE

==============================================================================
*/
/*
================
Con_CharEvent

Console input
================
*/
void Con_CharEvent( int key )
{
	// distribute the key down event to the apropriate handler
	if( cls.key_dest == key_console )
	{
		// no tilda or backtick in console is supported
		if( key == '`' || key == '~' )
		{
			Con_ToggleConsole_f();
			return;
		}

		// ctrl-c copies the selection, without it clears the input line
		if( key == 'c' - 'a' + 1 && Con_HasSelection( ))
		{
			Con_CopySelection();
			return;
		}

		if( Con_NewStyle( ) && con.filter_focus )
		{
			Field_CharEvent( &con.filter, key );
			con.backscroll = 0;
			return;
		}

		Field_CharEvent( &con.input, key );
		Con_InputCompletion();
	}
	else if( cls.key_dest == key_message )
	{
		Field_CharEvent( &con.chat, key );
	}
}

static int Con_LoadSimpleConback( const char *name, int flags )
{
	for( int i = 0; i < 5; i++ )
	{
		string path;

		switch( i )
		{
		case 0:
			Q_snprintf( path, sizeof( path ), "gfx/shell/%s.dds", name );
			break;
		case 1:
			Q_snprintf( path, sizeof( path ), "gfx/shell/%s.bmp", name );
			break;
		case 2:
			Q_snprintf( path, sizeof( path ), "gfx/shell/%s.tga", name );
			break;
		case 3:
			Q_snprintf( path, sizeof( path ), "cached/%s640", name );
			break;
		case 4:
			Q_snprintf( path, sizeof( path ), "cached/%s", name );
			break;
		}

		if( g_fsapi.FileExists( path, false ))
		{
			int gl_texturenum = ref.dllFuncs.GL_LoadTexture( path, NULL, 0, flags );

			if( gl_texturenum )
				return gl_texturenum;
		}
	}

	return 0;
}

/*
=========
Con_VidInit

INTERNAL RESOURCE
=========
*/
void Con_VidInit( void )
{
	const uint flags = TF_IMAGE|TF_ALLOW_NEAREST;

	if( !con.historyLoaded )
	{
		Con_LoadHistory( &con.history );
		con.historyLoaded = true;
	}

	if( Sys_CheckParm( "-oldfont" ))
		Cvar_DirectSet( &con_oldfont, "1" );

	con.bgimage_dirty = true; // renderer was restarted, textures are gone

	Con_LoadConchars();
	Con_CheckResize();

#if XASH_LOW_MEMORY
	con.background = R_GetBuiltinTexture( REF_GRAY_TEXTURE );
#else
	// loading console image
	con.background = Con_LoadSimpleConback( host.allow_console ? "conback" : "loading", flags );

	if( !con.background ) // last chance - quake conback image
	{
		fs_offset_t length = 0;
		const byte *buf;

		// quake games always use fixed width fonts, hl games only use variable width
		// and we want to store buildnumber only in quake
		if( con.curFont && con.curFont->type == FONT_FIXED && ( buf = ref.dllFuncs.R_GetTextureOriginalBuffer( con.curFont->hFontTexture )) != NULL )
		{
			lmp_t	*cb = (lmp_t *)FS_LoadFile( "gfx/conback.lmp", &length, false );

			// another sanity test, quake background is always 320x200
			if( cb && cb->width == 320 && cb->height == 200 )
			{
				char ver[64];
				int len = Q_snprintf( ver, 64, "%i", Q_buildnum( )); // can store only buildnum
				byte *dest = (byte *)(cb + 1) + 320 * 186 + 320 - 11 - 8 * len;
				int y = len;
				for( int x = 0; x < y; x++ )
					Con_DrawCharToConback( ver[x], buf, dest + (x << 3));
				con.background = ref.dllFuncs.GL_LoadTexture( "#gfx/conback.lmp", (byte *)cb, length, TF_IMAGE );
			}
			if( cb ) Mem_Free( cb );
		}

		if( !con.background ) // trying the load unmodified conback
			con.background = ref.dllFuncs.GL_LoadTexture( "gfx/conback.lmp", NULL, 0, TF_IMAGE );
	}

	// missed console image will be replaced as gray background like X-Ray or Crysis
	if( con.background == R_GetBuiltinTexture( REF_DEFAULT_TEXTURE ) || con.background == 0 )
		con.background = R_GetBuiltinTexture( REF_GRAY_TEXTURE );
#endif
}

/*
=========
Con_InvalidateFonts

=========
*/
void Con_InvalidateFonts( void )
{
	for( int i = 0; i < ARRAYSIZE( con.chars ); i++ )
		CL_FreeFont( &con.chars[i] );
	con.curFont = NULL;
}

/*
=========
Con_FastClose

immediately close the console
=========
*/
void Con_FastClose( void )
{
	Con_ClearField( &con.input );
	Con_ClearNotify();
	con.showlines = 0;
	con.vislines = 0;
}

/*
=========
Con_DefaultColor

called from MainUI
=========
*/
void Con_DefaultColor( int r, int g, int b, qboolean gameui )
{
	r = bound( 0, r, 255 );
	g = bound( 0, g, 255 );
	b = bound( 0, b, 255 );

	// gameui wants to override console color... check if it's not default
	if( gameui && ( g_color_table[7][0] != r || g_color_table[7][1] != g || g_color_table[7][2] != b ))
	{
		// yes, different from default orange, disable con_color
		SetBits( con_color.flags, FCVAR_READ_ONLY );
		ClearBits( con_color.flags, FCVAR_CHANGED );
	}

	MakeRGBA( g_color_table[7], r, g, b, 255 );
}

#if XASH_ENGINE_TESTS
#include "tests.h"

static void Test_RunConHistory( void )
{
	con_history_t hist = { 0 };
	field_t input = { 0 };
	const char *strs1[] = { "map t0a0", "quit", "wtf", "wtf", "", "nyan" };
	const char *strs2[] = { "nyan", "wtf", "quit", "map t0a0" };
	const char *testbackup = "unfinished_edit";

	for( int i = 0; i < ARRAYSIZE( strs1 ); i++ )
	{
		Field_Set( &input, strs1[i] );
		Con_HistoryAppend( &hist, &input );
	}

	Field_Set( &input, testbackup );

	for( int i = 0; i < ARRAYSIZE( strs2 ); i++ )
	{
		Con_HistoryUp( &hist, &input );
		TASSERT_STR( input.buffer, strs2[i] );
	}

	// check for overrun
	Con_HistoryUp( &hist, &input );

	for( int i = ARRAYSIZE( strs2 ) - 1; i >= 0; i-- )
	{
		TASSERT_STR( input.buffer, strs2[i] );
		Con_HistoryDown( &hist, &input );
	}

	TASSERT_STR( input.buffer, testbackup );
}

void Test_RunCon( void )
{
	TRUN( Test_RunConHistory() );
}

#endif /* XASH_ENGINE_TESTS */
