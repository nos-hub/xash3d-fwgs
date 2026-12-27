/*
gl_demofx.c - cinematic effects for the demo tools (SourceSurge)

post processing on the 3D scene target (color grading, brightness / contrast /
saturation, depth view, depth of field, motion blur) and a world clip box.
the HUD is drawn later into the screen target, so it is never affected.

everything is driven by r_demo_* cvars, the engine side (cl_demo.c) only sets them.
*/

#include <stdio.h>
#include "gl_local.h"

// post processing
CVAR_DEFINE_AUTO( r_demo_bright, "0", 0, "demo fx: brightness offset (-1 .. 1)" );
CVAR_DEFINE_AUTO( r_demo_contrast, "1", 0, "demo fx: contrast (0 .. 3)" );
CVAR_DEFINE_AUTO( r_demo_sat, "1", 0, "demo fx: saturation (0 = grayscale, 1 = normal, 2 = vivid)" );
CVAR_DEFINE_AUTO( r_demo_tint, "255 255 255", 0, "demo fx: color filter multiplier (r g b, 0-255)" );
CVAR_DEFINE_AUTO( r_demo_depthview, "0", 0, "demo fx: show the depth buffer instead of the picture" );
CVAR_DEFINE_AUTO( r_demo_depthmax, "2048", 0, "demo fx: depth view range in units" );
CVAR_DEFINE_AUTO( r_demo_dof, "0", 0, "demo fx: depth of field amount (0 = off)" );
CVAR_DEFINE_AUTO( r_demo_dofdist, "300", 0, "demo fx: depth of field focus distance in units" );
CVAR_DEFINE_AUTO( r_demo_dofrange, "400", 0, "demo fx: depth of field focus range in units" );
CVAR_DEFINE_AUTO( r_demo_mblur, "0", 0, "demo fx: motion blur amount (0 .. 0.95)" );

CVAR_DEFINE_AUTO( r_demo_noworld, "0", 0, "demo fx: don't draw the map (only entities and players)" );
CVAR_DEFINE_AUTO( r_demo_bgcolor, "0 0 0", 0, "demo fx: background color when the map is hidden or clipped (r g b)" );

// world clip box around a point (the engine sets the center to the target player)
CVAR_DEFINE_AUTO( r_demo_clip, "0", 0, "demo fx: only draw map geometry inside a box around the target" );
CVAR_DEFINE_AUTO( r_demo_clipradius, "512", 0, "demo fx: half size of the world clip box" );
CVAR_DEFINE_AUTO( r_demo_clip_x, "0", 0, "demo fx: clip box center x (set by the engine)" );
CVAR_DEFINE_AUTO( r_demo_clip_y, "0", 0, "demo fx: clip box center y (set by the engine)" );
CVAR_DEFINE_AUTO( r_demo_clip_z, "0", 0, "demo fx: clip box center z (set by the engine)" );

// player looks (used by gl_studio.c)
CVAR_DEFINE_AUTO( r_demo_pmode, "0", 0, "demo players: 0 normal, 1 solid color, 2 shaded color, 3 wireframe" );
CVAR_DEFINE_AUTO( r_demo_pmaterial, "0", 0, "demo players: skin override 0 skin, 1 white, 2 gray, 3 black, 4 checker" );
CVAR_DEFINE_AUTO( r_demo_pthrough, "0", 0, "demo players: draw through walls (chams) with r_demo_phidden color" );
CVAR_DEFINE_AUTO( r_demo_pcolor, "0 255 0", 0, "demo players: visible color (r g b)" );
CVAR_DEFINE_AUTO( r_demo_phidden, "255 0 0", 0, "demo players: color of the parts behind walls (r g b)" );
CVAR_DEFINE_AUTO( r_demo_pglow, "0", 0, "demo players: glow shell strength (0 = off, 1 - 255)" );
CVAR_DEFINE_AUTO( r_demo_pglowcolor, "80 160 255", 0, "demo players: glow color (r g b)" );
CVAR_DEFINE_AUTO( r_demo_poutline, "0", 0, "demo players: outline on/off" );
CVAR_DEFINE_AUTO( r_demo_poutwidth, "2.5", 0, "demo players: outline line width" );
CVAR_DEFINE_AUTO( r_demo_poutcolor, "255 255 255", 0, "demo players: outline color (r g b)" );

/*
=================
R_DemoParseColor

"r g b" (0-255) to 0..1, white when the string is broken
=================
*/
void R_DemoParseColor( const convar_t *cv, float *rgb )
{
	int r = 255, g = 255, b = 255;

	if( cv && cv->string && sscanf( cv->string, "%i %i %i", &r, &g, &b ) != 3 )
		r = g = b = 255;

	rgb[0] = bound( 0, r, 255 ) / 255.0f;
	rgb[1] = bound( 0, g, 255 ) / 255.0f;
	rgb[2] = bound( 0, b, 255 ) / 255.0f;
}

/*
=================
R_DemoFxInit
=================
*/
void R_DemoFxInit( void )
{
	gEngfuncs.Cvar_RegisterVariable( &r_demo_bright );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_contrast );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_sat );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_tint );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_depthview );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_depthmax );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_dof );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_dofdist );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_dofrange );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_mblur );

	gEngfuncs.Cvar_RegisterVariable( &r_demo_noworld );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_bgcolor );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_clip );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_clipradius );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_clip_x );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_clip_y );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_clip_z );

	gEngfuncs.Cvar_RegisterVariable( &r_demo_pmode );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_pmaterial );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_pthrough );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_pcolor );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_phidden );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_pglow );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_pglowcolor );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_poutline );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_poutwidth );
	gEngfuncs.Cvar_RegisterVariable( &r_demo_poutcolor );
}

/*
=================
R_DemoFxClearBackground

when the map is hidden or clipped nothing covers the old picture (the HL1 "hall of mirrors"),
so the color buffer is cleared to a flat color first
=================
*/
void R_DemoFxClearBackground( void )
{
	float c[3];

	if( !r_demo_noworld.value && !r_demo_clip.value )
		return;

	if( FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP|RF_ONLY_CLIENTDRAW ))
		return;

	R_DemoParseColor( &r_demo_bgcolor, c );
	pglClearColor( c[0], c[1], c[2], 1.0f );
	pglClear( GL_COLOR_BUFFER_BIT );
	pglClearColor( 0.5f, 0.5f, 0.5f, 1.0f );
}

/*
=============================================================================

WORLD CLIP BOX

=============================================================================
*/
/*
=================
R_DemoFxWorldClip

six user clip planes keep only the map geometry inside a box around the target.
call it after R_SetupGL (the planes are stored in eye space when set)
=================
*/
void R_DemoFxWorldClip( qboolean enable )
{
	static qboolean	active = false;
	int		i;

	if( enable && r_demo_clip.value && !FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ))
	{
		const double	r = Q_max( 32.0f, r_demo_clipradius.value );
		const double	c[3] = { r_demo_clip_x.value, r_demo_clip_y.value, r_demo_clip_z.value };

		for( i = 0; i < 3; i++ )
		{
			double lo[4] = { 0, 0, 0, 0 }, hi[4] = { 0, 0, 0, 0 };

			lo[i] = 1.0;
			lo[3] = -( c[i] - r );	// keeps coord >= center - r
			hi[i] = -1.0;
			hi[3] = c[i] + r;	// keeps coord <= center + r

			pglClipPlane( GL_CLIP_PLANE0 + i * 2, lo );
			pglClipPlane( GL_CLIP_PLANE0 + i * 2 + 1, hi );
			pglEnable( GL_CLIP_PLANE0 + i * 2 );
			pglEnable( GL_CLIP_PLANE0 + i * 2 + 1 );
		}

		active = true;
	}
	else if( active )
	{
		for( i = 0; i < 6; i++ )
			pglDisable( GL_CLIP_PLANE0 + i );

		active = false;
	}
}

/*
=============================================================================

POST PROCESSING

=============================================================================
*/
static const char *fx_vertex_src =
	"varying vec2 uv;\n"
	"void main()\n"
	"{\n"
	"	uv = gl_MultiTexCoord0.xy;\n"
	"	gl_Position = ftransform();\n"
	"}\n";

static const char *fx_fragment_src =
	"uniform sampler2D tColor;\n"
	"uniform sampler2D tDepth;\n"
	"uniform sampler2D tPrev;\n"
	"uniform vec2 texel;\n"
	"uniform vec3 grade;\n"		// brightness, contrast, saturation
	"uniform vec3 tint;\n"
	"uniform vec2 depthView;\n"		// on/off, range
	"uniform vec4 dof;\n"		// amount, focus, range, max radius in pixels
	"uniform vec2 zrange;\n"		// near, far
	"uniform float mblur;\n"
	"varying vec2 uv;\n"
	"float linearDepth( float d )\n"
	"{\n"
	"	float z = d * 2.0 - 1.0;\n"
	"	return 2.0 * zrange.x * zrange.y / ( zrange.y + zrange.x - z * ( zrange.y - zrange.x ));\n"
	"}\n"
	"void main()\n"
	"{\n"
	"	vec3 c = texture2D( tColor, uv ).rgb;\n"
	"	float lin = linearDepth( texture2D( tDepth, uv ).r );\n"
	"	if( dof.x > 0.0 )\n"
	"	{\n"
	"		float coc = clamp( abs( lin - dof.y ) / dof.z, 0.0, 1.0 ) * dof.x * dof.w;\n"
	"		vec3 acc = c;\n"
	"		float sum = 1.0;\n"
	"		for( int i = 0; i < 16; i++ )\n"
	"		{\n"
	"			float a = float( i ) * 2.39996;\n"		// golden angle spiral
	"			float r = sqrt(( float( i ) + 0.5 ) / 16.0 );\n"
	"			vec2 o = vec2( cos( a ), sin( a )) * r * coc * texel;\n"
	"			acc += texture2D( tColor, uv + o ).rgb;\n"
	"			sum += 1.0;\n"
	"		}\n"
	"		c = acc / sum;\n"
	"	}\n"
	"	if( depthView.x > 0.5 )\n"
	"		c = vec3( 1.0 - clamp( lin / depthView.y, 0.0, 1.0 ));\n"
	"	c *= tint;\n"
	"	float l = dot( c, vec3( 0.299, 0.587, 0.114 ));\n"
	"	c = mix( vec3( l ), c, grade.z );\n"
	"	c = ( c - 0.5 ) * grade.y + 0.5 + grade.x;\n"
	"	if( mblur > 0.0 )\n"
	"		c = mix( c, texture2D( tPrev, uv ).rgb, mblur );\n"
	"	gl_FragColor = vec4( clamp( c, 0.0, 1.0 ), 1.0 );\n"
	"}\n";

static struct
{
	GLuint		program;
	qboolean	tried;
	GLuint		color, depth, prev;	// GL texture names
	int		width, height;
	qboolean	prev_valid;

	// uniform locations
	GLint		u_color, u_depth, u_prev, u_texel, u_grade, u_tint, u_depthview, u_dof, u_zrange, u_mblur;
} fx;

static GLuint R_DemoFxCompile( GLenum type, const char *src )
{
	GLuint		sh = (GLuint)pglCreateShaderObjectARB( type );
	GLint		ok = 0;

	pglShaderSourceARB( sh, 1, &src, NULL );
	pglCompileShaderARB( sh );
	pglGetObjectParameterivARB( sh, GL_OBJECT_COMPILE_STATUS_ARB, &ok );

	if( !ok )
	{
		char log[1024] = { 0 };

		pglGetInfoLogARB( sh, sizeof( log ) - 1, NULL, log );
		gEngfuncs.Con_Printf( S_ERROR "demo fx shader: %s\n", log );
		pglDeleteObjectARB( sh );
		return 0;
	}

	return (GLuint)sh;
}

static qboolean R_DemoFxBuildProgram( void )
{
	GLuint	vs, fs;
	GLint	ok = 0;

	if( fx.program ) return true;
	if( fx.tried ) return false;
	fx.tried = true;

	if( !GL_Support( GL_SHADER_GLSL100_EXT ))
	{
		gEngfuncs.Con_Printf( S_ERROR "demo fx: this GL context has no shader support\n" );
		return false;
	}

	vs = R_DemoFxCompile( GL_VERTEX_SHADER_ARB, fx_vertex_src );
	fs = R_DemoFxCompile( GL_FRAGMENT_SHADER_ARB, fx_fragment_src );
	if( !vs || !fs ) return false;

	fx.program = (GLuint)pglCreateProgramObjectARB();
	pglAttachObjectARB( fx.program, vs );
	pglAttachObjectARB( fx.program, fs );
	pglLinkProgramARB( fx.program );
	pglGetObjectParameterivARB( fx.program, GL_OBJECT_LINK_STATUS_ARB, &ok );

	if( !ok )
	{
		char log[1024] = { 0 };

		pglGetInfoLogARB( fx.program, sizeof( log ) - 1, NULL, log );
		gEngfuncs.Con_Printf( S_ERROR "demo fx link: %s\n", log );
		pglDeleteObjectARB( fx.program );
		fx.program = 0;
		return false;
	}

	fx.u_color = pglGetUniformLocationARB( fx.program, "tColor" );
	fx.u_depth = pglGetUniformLocationARB( fx.program, "tDepth" );
	fx.u_prev = pglGetUniformLocationARB( fx.program, "tPrev" );
	fx.u_texel = pglGetUniformLocationARB( fx.program, "texel" );
	fx.u_grade = pglGetUniformLocationARB( fx.program, "grade" );
	fx.u_tint = pglGetUniformLocationARB( fx.program, "tint" );
	fx.u_depthview = pglGetUniformLocationARB( fx.program, "depthView" );
	fx.u_dof = pglGetUniformLocationARB( fx.program, "dof" );
	fx.u_zrange = pglGetUniformLocationARB( fx.program, "zrange" );
	fx.u_mblur = pglGetUniformLocationARB( fx.program, "mblur" );

	return true;
}

static GLuint R_DemoFxMakeTexture( int width, int height, qboolean depth )
{
	GLuint	tex = 0;

	pglGenTextures( 1, &tex );
	pglBindTexture( GL_TEXTURE_2D, tex );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );

	if( depth ) pglTexImage2D( GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, width, height, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL );
	else pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );

	return tex;
}

static void R_DemoFxFreeTextures( void )
{
	if( fx.color ) pglDeleteTextures( 1, &fx.color );
	if( fx.depth ) pglDeleteTextures( 1, &fx.depth );
	if( fx.prev ) pglDeleteTextures( 1, &fx.prev );

	fx.color = fx.depth = fx.prev = 0;
	fx.width = fx.height = 0;
	fx.prev_valid = false;
}

static qboolean R_DemoFxActive( void )
{
	float	tint[3];

	R_DemoParseColor( &r_demo_tint, tint );

	return r_demo_bright.value != 0.0f || r_demo_contrast.value != 1.0f || r_demo_sat.value != 1.0f
		|| tint[0] != 1.0f || tint[1] != 1.0f || tint[2] != 1.0f
		|| r_demo_depthview.value || r_demo_dof.value > 0.0f || r_demo_mblur.value > 0.0f;
}

/*
=================
R_DemoFxPostScene

called after the 3D scene was drawn (end of R_RenderFrame), before the HUD
=================
*/
void R_DemoFxPostScene( void )
{
	int	w, h;
	float	tint[3], blur;
	qboolean needdepth;

	if( !R_DemoFxActive( ))
	{
		fx.prev_valid = false;
		return;
	}

	// only the main view
	if( FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP|RF_DRAW_OVERVIEW|RF_ONLY_CLIENTDRAW ))
		return;

	if( GL_RenderTargetsActive() && tr.targets.msaa.fbo )
	{
		static qboolean warned;

		if( !warned )
		{
			gEngfuncs.Con_Printf( S_ERROR "demo fx doesn't work with multisampling (set gl_msaa_samples 0 and restart)\n" );
			warned = true;
		}
		return;
	}

	if( !R_DemoFxBuildProgram( ))
		return;

	if( GL_RenderTargetsActive() && tr.targets.scene.fbo )
	{
		// the 3D scene is in its own framebuffer (r_scene_scale != 1)
		GL_BindSceneTarget();
		w = tr.targets.scene.width;
		h = tr.targets.scene.height;
	}
	else
	{
		// the 3D scene is drawn straight into the window
		w = gpGlobals->width;
		h = gpGlobals->height;
	}

	if( w != fx.width || h != fx.height || !fx.color )
	{
		R_DemoFxFreeTextures();
		fx.color = R_DemoFxMakeTexture( w, h, false );
		fx.depth = R_DemoFxMakeTexture( w, h, true );
		fx.prev = R_DemoFxMakeTexture( w, h, false );
		fx.width = w;
		fx.height = h;
	}

	needdepth = r_demo_depthview.value || r_demo_dof.value > 0.0f;
	R_DemoParseColor( &r_demo_tint, tint );
	blur = fx.prev_valid ? bound( 0.0f, r_demo_mblur.value, 0.95f ) : 0.0f;

	// the frame time makes the blur look the same at any frame rate
	if( blur > 0.0f && tr.frametime > 0.0 )
		blur = powf( blur, (float)bound( 0.001, tr.frametime, 0.1 ) * 60.0f );

	// grab color (and depth) of the scene
	pglBindTexture( GL_TEXTURE_2D, fx.color );
	pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );

	if( needdepth )
	{
		pglBindTexture( GL_TEXTURE_2D, fx.depth );
		pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );
	}

	// full screen quad
	pglViewport( 0, 0, w, h );
	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadIdentity();
	pglOrtho( 0, 1, 0, 1, -1, 1 );
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadIdentity();

	pglDisable( GL_DEPTH_TEST );
	pglDepthMask( GL_FALSE );
	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	GL_Cull( GL_NONE );

	pglUseProgramObjectARB( fx.program );

	if( pglActiveTextureARB )
	{
		pglActiveTextureARB( GL_TEXTURE2_ARB );
		pglBindTexture( GL_TEXTURE_2D, fx.prev );
		pglActiveTextureARB( GL_TEXTURE1_ARB );
		pglBindTexture( GL_TEXTURE_2D, fx.depth );
		pglActiveTextureARB( GL_TEXTURE0_ARB );
	}

	pglBindTexture( GL_TEXTURE_2D, fx.color );

	pglUniform1iARB( fx.u_color, 0 );
	pglUniform1iARB( fx.u_depth, 1 );
	pglUniform1iARB( fx.u_prev, 2 );
	pglUniform2fARB( fx.u_texel, 1.0f / w, 1.0f / h );
	pglUniform3fARB( fx.u_grade, r_demo_bright.value, r_demo_contrast.value, r_demo_sat.value );
	pglUniform3fARB( fx.u_tint, tint[0], tint[1], tint[2] );
	pglUniform2fARB( fx.u_depthview, r_demo_depthview.value ? 1.0f : 0.0f, Q_max( 64.0f, r_demo_depthmax.value ));
	pglUniform4fARB( fx.u_dof, r_demo_dof.value, r_demo_dofdist.value, Q_max( 16.0f, r_demo_dofrange.value ), 12.0f );
	pglUniform2fARB( fx.u_zrange, 4.0f, Q_max( 256.0f, RI.farClip ));
	pglUniform1fARB( fx.u_mblur, blur );

	pglBegin( GL_QUADS );
	pglTexCoord2f( 0, 0 ); pglVertex2f( 0, 0 );
	pglTexCoord2f( 1, 0 ); pglVertex2f( 1, 0 );
	pglTexCoord2f( 1, 1 ); pglVertex2f( 1, 1 );
	pglTexCoord2f( 0, 1 ); pglVertex2f( 0, 1 );
	pglEnd();

	pglUseProgramObjectARB( 0 );

	// remember this picture for the next frame's motion blur
	if( r_demo_mblur.value > 0.0f )
	{
		pglBindTexture( GL_TEXTURE_2D, fx.prev );
		pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );
		fx.prev_valid = true;
	}
	else fx.prev_valid = false;

	// put the GL state back the way the renderer expects it
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();

	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	GL_Cull( GL_FRONT );

	// texture cache of the renderer doesn't know about our binds
	for( int i = 0; i < 3 && i < MAX_TEXTURE_UNITS; i++ )
	{
		glState.currentTextures[i] = -1;
		glState.currentTexturesIndex[i] = -1;
	}

	glState.activeTMU = 0;
}

/*
=================
R_DemoFxShutdown
=================
*/
void R_DemoFxShutdown( void )
{
	R_DemoFxFreeTextures();

	if( fx.program )
	{
		pglDeleteObjectARB( fx.program );
		fx.program = 0;
	}

	fx.tried = false;
}
