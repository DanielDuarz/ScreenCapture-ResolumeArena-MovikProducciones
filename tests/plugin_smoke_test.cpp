#include <FFGL.h>

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <dlfcn.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

void testLogCallback( char* msg ) {
	if( msg != nullptr ) {
		std::cout << "[HostLog] " << msg << "\n";
	}
}

bool createHeadlessGL41Context( CGLContextObj& outCtx ) {
	// Try hardware accelerated OpenGL 4.1 Core first, then software renderer (for headless CI VMs).
	const CGLPixelFormatAttribute hwAttrs[] = {
		kCGLPFAOpenGLProfile, static_cast< CGLPixelFormatAttribute >( kCGLOGLPVersion_3_2_Core ),
		kCGLPFAColorSize, static_cast< CGLPixelFormatAttribute >( 24 ),
		kCGLPFAAlphaSize, static_cast< CGLPixelFormatAttribute >( 8 ),
		kCGLPFAAccelerated,
		static_cast< CGLPixelFormatAttribute >( 0 )
	};

	const CGLPixelFormatAttribute swAttrs[] = {
		kCGLPFAOpenGLProfile, static_cast< CGLPixelFormatAttribute >( kCGLOGLPVersion_3_2_Core ),
		kCGLPFAColorSize, static_cast< CGLPixelFormatAttribute >( 24 ),
		kCGLPFAAlphaSize, static_cast< CGLPixelFormatAttribute >( 8 ),
		kCGLPFARendererID, static_cast< CGLPixelFormatAttribute >( kCGLRendererGenericFloatID ),
		static_cast< CGLPixelFormatAttribute >( 0 )
	};

	CGLPixelFormatObj pix = nullptr;
	GLint npix            = 0;
	CGLError err          = CGLChoosePixelFormat( hwAttrs, &pix, &npix );
	if( err != kCGLNoError || pix == nullptr ) {
		err = CGLChoosePixelFormat( swAttrs, &pix, &npix );
	}
	if( err != kCGLNoError || pix == nullptr ) {
		std::cerr << "Warning: Could not create headless CGL OpenGL 4.1 Core context (err=" << err << ").\n";
		return false;
	}

	err = CGLCreateContext( pix, nullptr, &outCtx );
	CGLDestroyPixelFormat( pix );
	if( err != kCGLNoError || outCtx == nullptr ) {
		std::cerr << "Warning: CGLCreateContext failed (err=" << err << ").\n";
		return false;
	}

	CGLSetCurrentContext( outCtx );
	return true;
}

bool checkGLStateClean( const char* stage ) {
	GLint prog = -1, vao = -1, vbo = -1, activeTex = -1, tex2d = -1, texRect = -1, rowLen = -1;
	glGetIntegerv( GL_CURRENT_PROGRAM, &prog );
	glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &vao );
	glGetIntegerv( GL_ARRAY_BUFFER_BINDING, &vbo );
	glGetIntegerv( GL_ACTIVE_TEXTURE, &activeTex );
	glGetIntegerv( GL_UNPACK_ROW_LENGTH, &rowLen );
	glActiveTexture( GL_TEXTURE0 );
	glGetIntegerv( GL_TEXTURE_BINDING_2D, &tex2d );
	glGetIntegerv( GL_TEXTURE_BINDING_RECTANGLE, &texRect );

	GLenum glErr = glGetError();
	if( glErr != GL_NO_ERROR || prog != 0 || vao != 0 || vbo != 0 || activeTex != GL_TEXTURE0 ||
	    tex2d != 0 || texRect != 0 || rowLen != 0 ) {
		std::cerr << "FAIL [" << stage << "] GL state dirty: err=" << glErr
		          << " prog=" << prog << " vao=" << vao << " vbo=" << vbo
		          << " activeTex=" << activeTex << " tex2d=" << tex2d
		          << " texRect=" << texRect << " rowLen=" << rowLen << "\n";
		return false;
	}
	return true;
}

} // namespace

int main( int argc, char** argv ) {
	std::cout << std::unitbuf;
	if( argc < 2 ) {
		std::cerr << "Usage: " << argv[ 0 ] << " <path/to/MovikScreenCapture.bundle/Contents/MacOS/MovikScreenCapture>\n";
		return 2;
	}

	const char* binaryPath = argv[ 1 ];
	void* handle           = dlopen( binaryPath, RTLD_NOW | RTLD_LOCAL );
	if( handle == nullptr ) {
		std::cerr << "FAIL: dlopen failed: " << dlerror() << "\n";
		return 1;
	}

	auto plugMainFn       = reinterpret_cast< FF_Main_FuncPtr >( dlsym( handle, "plugMain" ) );
	auto setLogCallbackFn = reinterpret_cast< FF_SetLogCallback_FuncPtr >( dlsym( handle, "SetLogCallback" ) );
	if( plugMainFn == nullptr ) {
		std::cerr << "FAIL: dlsym(plugMain) returned null\n";
		return 1;
	}
	if( setLogCallbackFn == nullptr ) {
		std::cerr << "FAIL: dlsym(SetLogCallback) returned null\n";
		return 1;
	}
	setLogCallbackFn( testLogCallback );

	FFMixed zero{};
	zero.UIntValue = 0;

	// 1. FF_GET_INFO
	FFMixed infoRes     = plugMainFn( FF_GET_INFO, zero, nullptr );
	auto* info          = reinterpret_cast< PluginInfoStruct* >( infoRes.PointerValue );
	if( info == nullptr ) {
		std::cerr << "FAIL: FF_GET_INFO returned null\n";
		return 1;
	}
	std::string pluginId( reinterpret_cast< const char* >( info->PluginUniqueID ), 4 );
	std::string pluginName( reinterpret_cast< const char* >( info->PluginName ),
	                        strnlen( reinterpret_cast< const char* >( info->PluginName ), 16 ) );
	std::cout << "Loaded FFGL Plugin: id=" << pluginId << " name=\"" << pluginName
	          << "\" api=" << info->APIMajorVersion << "." << info->APIMinorVersion
	          << " type=" << info->PluginType << "\n";

	if( pluginId != "MVSC" || info->PluginType != FF_SOURCE || info->APIMajorVersion != 2 ) {
		std::cerr << "FAIL: Unexpected plugin metadata\n";
		return 1;
	}

	// 2. FF_INITIALISE_V2
	FFMixed initRes = plugMainFn( FF_INITIALISE_V2, zero, nullptr );
	if( initRes.UIntValue != FF_SUCCESS ) {
		std::cerr << "FAIL: FF_INITIALISE_V2 failed (" << initRes.UIntValue << ")\n";
		return 1;
	}

	// 3. Inspect parameters
	FFMixed numParamsRes = plugMainFn( FF_GET_NUM_PARAMETERS, zero, nullptr );
	const FFUInt32 numParams = numParamsRes.UIntValue;
	std::cout << "Parameter count: " << numParams << "\n";
	if( numParams != 13 ) {
		std::cerr << "FAIL: Expected 13 parameters, got " << numParams << "\n";
		return 1;
	}

	for( FFUInt32 i = 0; i < numParams; ++i ) {
		FFMixed idx{};
		idx.UIntValue = i;
		FFMixed nameRes = plugMainFn( FF_GET_PARAMETER_NAME, idx, nullptr );
		FFMixed typeRes = plugMainFn( FF_GET_PARAMETER_TYPE, idx, nullptr );
		const char* pname = reinterpret_cast< const char* >( nameRes.PointerValue );
		std::cout << "  [" << i << "] " << ( pname ? pname : "<null>" ) << " (type=" << typeRes.UIntValue << ")\n";
	}

	// 4. OpenGL 4.1 Core lifecycle & render smoke test
	CGLContextObj glCtx = nullptr;
	if( createHeadlessGL41Context( glCtx ) ) {
		std::cout << "OpenGL Renderer: " << reinterpret_cast< const char* >( glGetString( GL_RENDERER ) )
		          << " / Version: " << reinterpret_cast< const char* >( glGetString( GL_VERSION ) ) << "\n";

		// Create an offscreen FBO matching Resolume's host FBO
		GLuint fbo = 0, colorTex = 0;
		glGenFramebuffers( 1, &fbo );
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glGenTextures( 1, &colorTex );
		glBindTexture( GL_TEXTURE_2D, colorTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, 1280, 720, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0 );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glViewport( 0, 0, 1280, 720 );

		FFGLViewportStruct vp{ 0, 0, 1280, 720 };
		FFMixed vpArg{};
		vpArg.PointerValue = &vp;

		FFMixed instRes = plugMainFn( FF_INSTANTIATE_GL, vpArg, nullptr );
		FFInstanceID inst = instRes.PointerValue;
		if( inst == nullptr ) {
			std::cerr << "FAIL: FF_INSTANTIATE_GL returned null\n";
			return 1;
		}
		if( !checkGLStateClean( "InitGL" ) ) {
			return 1;
		}

		// Connect
		FFMixed connRes = plugMainFn( FF_CONNECT, zero, inst );
		if( connRes.UIntValue != FF_SUCCESS ) {
			std::cerr << "FAIL: FF_CONNECT failed\n";
			return 1;
		}

		// Exercise parameters & render frames
		for( int frame = 0; frame < 5; ++frame ) {
			SetParameterStruct sp{};
			sp.ParameterNumber       = 8; // Fit Mode
			sp.NewParameterValue.UIntValue = 0;
			float fitVal = static_cast< float >( frame % 3 );
			std::memcpy( &sp.NewParameterValue.UIntValue, &fitVal, sizeof( float ) );
			FFMixed spArg{};
			spArg.PointerValue = &sp;
			plugMainFn( FF_SET_PARAMETER, spArg, inst );

			ProcessOpenGLStruct pogl{};
			pogl.numInputTextures = 0;
			pogl.inputTextures    = nullptr;
			pogl.HostFBO          = fbo;
			FFMixed poglArg{};
			poglArg.PointerValue = &pogl;

			FFMixed procRes = plugMainFn( FF_PROCESS_OPENGL, poglArg, inst );
			if( procRes.UIntValue != FF_SUCCESS ) {
				std::cerr << "FAIL: FF_PROCESS_OPENGL failed on frame " << frame << "\n";
				return 1;
			}
			if( !checkGLStateClean( "ProcessOpenGL" ) ) {
				return 1;
			}

			// Poll FFGL parameter events just like Resolume Arena
			GetParamEventsStruct evQuery{};
			evQuery.events    = nullptr;
			evQuery.numEvents = 0;
			FFMixed evArg{};
			evArg.PointerValue = &evQuery;
			plugMainFn( FF_GET_PARAMETER_EVENTS, evArg, inst );
			if( evQuery.numEvents > 0 ) {
				std::vector< ParamEventStruct > evBuf( evQuery.numEvents );
				evQuery.events = evBuf.data();
				plugMainFn( FF_GET_PARAMETER_EVENTS, evArg, inst );
			}
		}

		// Disconnect & DeInstantiate
		plugMainFn( FF_DISCONNECT, zero, inst );
		plugMainFn( FF_DEINSTANTIATE_GL, zero, inst );
		if( !checkGLStateClean( "DeInitGL" ) ) {
			return 1;
		}

		glBindFramebuffer( GL_FRAMEBUFFER, 0 );
		glDeleteTextures( 1, &colorTex );
		glDeleteFramebuffers( 1, &fbo );
		CGLSetCurrentContext( nullptr );
		CGLDestroyContext( glCtx );
		std::cout << "OpenGL 4.1 Core render + state-guard verification PASSED!\n";
	} else {
		std::cout << "Skipping GL draw check (no headless CGL context available on runner).\n";
	}

	plugMainFn( FF_DEINITIALISE, zero, nullptr );
	dlclose( handle );
	std::cout << "ALL SMOKE TESTS PASSED!\n";
	return 0;
}
