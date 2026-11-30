#include "MovikScreenCapture.h"
#include "GLStateGuard.h"

#include <IOSurface/IOSurface.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace movik {
namespace {

enum ParamID : FFUInt32 {
	PT_CAPTURE_MODE = 0,
	PT_SOURCE,
	PT_REFRESH,

	PT_SHOW_CURSOR,
	PT_FRAME_RATE,
	PT_RESOLUTION,
	PT_ON_SIGNAL_LOST,

	PT_FIT_MODE,
	PT_CROP_LEFT,
	PT_CROP_RIGHT,
	PT_CROP_TOP,
	PT_CROP_BOTTOM,
};

static const char* kVertexShaderSrc = R"GLSL(#version 410 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;

out vec2 vUV;

void main() {
	gl_Position = vec4(aPos, 0.0, 1.0);
	vUV = aUV;
}
)GLSL";

static const char* kFragmentShaderSrc = R"GLSL(#version 410 core
uniform sampler2DRect uCaptureTex;
uniform vec2 uTexSize;
uniform vec2 uViewportSize;
uniform vec4 uCrop;      // (left, right, top, bottom) in [0.0, 0.49]
uniform int uFitMode;    // 0 = Fit, 1 = Fill, 2 = Stretch
uniform int uHasTexture; // 0 = Clear transparent, 1 = Sample captureTex

in vec2 vUV; // (0,0) = Top-Left, (1,1) = Bottom-Right

out vec4 fragColor;

void main() {
	if (uHasTexture == 0 || uTexSize.x <= 0.0 || uTexSize.y <= 0.0) {
		fragColor = vec4(0.0, 0.0, 0.0, 0.0);
		return;
	}

	vec2 cropMin  = vec2(uCrop.x, uCrop.z);
	vec2 cropSize = max(vec2(0.01), vec2(1.0 - uCrop.x - uCrop.y, 1.0 - uCrop.z - uCrop.w));
	vec2 effSize  = uTexSize * cropSize;

	float srcAspect = effSize.x / max(1.0, effSize.y);
	float dstAspect = uViewportSize.x / max(1.0, uViewportSize.y);

	vec2 p = vUV - vec2(0.5);

	if (uFitMode == 0) {
		// Fit (Letterbox / Pillarbox keeping exact aspect ratio)
		if (srcAspect > dstAspect) {
			p.y *= (srcAspect / dstAspect);
		} else {
			p.x *= (dstAspect / srcAspect);
		}
	} else if (uFitMode == 1) {
		// Fill (Cover viewport without distortion)
		if (srcAspect > dstAspect) {
			p.x *= (dstAspect / srcAspect);
		} else {
			p.y *= (srcAspect / dstAspect);
		}
	}
	// uFitMode == 2 -> Stretch (no aspect correction)

	vec2 localUV = p + vec2(0.5);
	if (localUV.x < 0.0 || localUV.x > 1.0 || localUV.y < 0.0 || localUV.y > 1.0) {
		fragColor = vec4(0.0, 0.0, 0.0, 0.0);
		return;
	}

	vec2 srcNorm    = cropMin + localUV * cropSize;
	vec2 texelCoord = clamp(srcNorm * uTexSize, vec2(0.5), uTexSize - vec2(0.5));
	fragColor       = texture(uCaptureTex, texelCoord);
}
)GLSL";

GLuint compileShader( GLenum type, const char* source ) {
	GLuint shader = glCreateShader( type );
	if( shader == 0 ) {
		return 0;
	}
	glShaderSource( shader, 1, &source, nullptr );
	glCompileShader( shader );

	GLint status = GL_FALSE;
	glGetShaderiv( shader, GL_COMPILE_STATUS, &status );
	if( status != GL_TRUE ) {
		char infoLog[ 512 ] = {};
		glGetShaderInfoLog( shader, sizeof( infoLog ), nullptr, infoLog );
		FFGLLog::LogToHost( ( std::string( "[MovikScreenCapture] Shader compile error: " ) + infoLog ).c_str() );
		glDeleteShader( shader );
		return 0;
	}
	return shader;
}

} // namespace

// Register FFGL 2.1/2.2 Source plugin (compatible with Resolume Arena 7.4+ including 7.16.0)
static CFFGLPluginInfo PluginInfo(
	PluginFactory< MovikScreenCapture >,
	"MVSC",
	"Movik Screen Capture",
	2,
	1,
	1,
	0,
	FF_SOURCE,
	"Zero-copy macOS Screen & Window Capture (ScreenCaptureKit + IOSurface)",
	"Movik Producciones - Native macOS FFGL Screen & Window Capture"
);

MovikScreenCapture::MovikScreenCapture() : CFFGLPlugin( false ) {
	SetMinInputs( 0 );
	SetMaxInputs( 0 );

	// --- Group: Source ---
	SetOptionParamInfo( PT_CAPTURE_MODE, "Capture Mode", 2, captureModeParam_ );
	SetParamElementInfo( PT_CAPTURE_MODE, 0, "Window", 0.0f );
	SetParamElementInfo( PT_CAPTURE_MODE, 1, "Display", 1.0f );
	SetParamGroup( PT_CAPTURE_MODE, "Source" );

	SetOptionParamInfo( PT_SOURCE, "Source", 1, sourceIndexParam_ );
	SetParamElementInfo( PT_SOURCE, 0, "-- Press Refresh or Trigger Clip --", 0.0f );
	SetParamGroup( PT_SOURCE, "Source" );

	SetParamInfof( PT_REFRESH, "Refresh Sources", FF_TYPE_EVENT );
	SetParamGroup( PT_REFRESH, "Source" );

	// --- Group: Capture ---
	SetParamInfo( PT_SHOW_CURSOR, "Show Cursor", FF_TYPE_BOOLEAN, showCursorParam_ );
	SetParamGroup( PT_SHOW_CURSOR, "Capture" );

	SetOptionParamInfo( PT_FRAME_RATE, "Frame Rate", 3, frameRateParam_ );
	SetParamElementInfo( PT_FRAME_RATE, 0, "30 FPS", 0.0f );
	SetParamElementInfo( PT_FRAME_RATE, 1, "60 FPS", 1.0f );
	SetParamElementInfo( PT_FRAME_RATE, 2, "120 FPS", 2.0f );
	SetParamGroup( PT_FRAME_RATE, "Capture" );

	SetOptionParamInfo( PT_RESOLUTION, "Resolution", 3, resolutionParam_ );
	SetParamElementInfo( PT_RESOLUTION, 0, "Native (1x)", 0.0f );
	SetParamElementInfo( PT_RESOLUTION, 1, "Retina (2x)", 1.0f );
	SetParamElementInfo( PT_RESOLUTION, 2, "Cap 1080p", 2.0f );
	SetParamGroup( PT_RESOLUTION, "Capture" );

	SetOptionParamInfo( PT_ON_SIGNAL_LOST, "On Signal Lost", 2, onSignalLostParam_ );
	SetParamElementInfo( PT_ON_SIGNAL_LOST, 0, "Clear (Transparent)", 0.0f );
	SetParamElementInfo( PT_ON_SIGNAL_LOST, 1, "Hold Last Frame", 1.0f );
	SetParamGroup( PT_ON_SIGNAL_LOST, "Capture" );

	// --- Group: Framing & Crop ---
	SetOptionParamInfo( PT_FIT_MODE, "Fit Mode", 3, fitModeParam_ );
	SetParamElementInfo( PT_FIT_MODE, 0, "Fit (Keep Aspect)", 0.0f );
	SetParamElementInfo( PT_FIT_MODE, 1, "Fill (Cover)", 1.0f );
	SetParamElementInfo( PT_FIT_MODE, 2, "Stretch", 2.0f );
	SetParamGroup( PT_FIT_MODE, "Framing & Crop" );

	SetParamInfo( PT_CROP_LEFT, "Crop Left", FF_TYPE_STANDARD, cropLeftParam_ );
	SetParamRange( PT_CROP_LEFT, 0.0f, 0.49f );
	SetParamGroup( PT_CROP_LEFT, "Framing & Crop" );

	SetParamInfo( PT_CROP_RIGHT, "Crop Right", FF_TYPE_STANDARD, cropRightParam_ );
	SetParamRange( PT_CROP_RIGHT, 0.0f, 0.49f );
	SetParamGroup( PT_CROP_RIGHT, "Framing & Crop" );

	SetParamInfo( PT_CROP_TOP, "Crop Top", FF_TYPE_STANDARD, cropTopParam_ );
	SetParamRange( PT_CROP_TOP, 0.0f, 0.49f );
	SetParamGroup( PT_CROP_TOP, "Framing & Crop" );

	SetParamInfo( PT_CROP_BOTTOM, "Crop Bottom", FF_TYPE_STANDARD, cropBottomParam_ );
	SetParamRange( PT_CROP_BOTTOM, 0.0f, 0.49f );
	SetParamGroup( PT_CROP_BOTTOM, "Framing & Crop" );
}

MovikScreenCapture::~MovikScreenCapture() {
	if( engine_ ) {
		engine_->stopCapture();
		engine_.reset();
	}
	releaseBoundFrame();
}

FFResult MovikScreenCapture::InitGL( const FFGLViewportStruct* vp ) {
	if( vp != nullptr ) {
		currentViewport = *vp;
	}

	GLStateGuard guard;
	if( !compileRenderPipeline() ) {
		return FF_FAIL;
	}

	glInitialized_ = true;

	// Create capture engine lazily in InitGL (never in constructor/prototype scan).
	if( !engine_ ) {
		engine_ = std::make_unique< ScreenCaptureEngine >( []( const std::string& msg ) {
			FFGLLog::LogToHost( msg.c_str() );
		} );
	}

	// Non-intrusive initial enumeration (does not pop permission dialog until Connect/Refresh).
	engine_->refreshSourcesAsync( false );
	return FF_SUCCESS;
}

FFResult MovikScreenCapture::DeInitGL() {
	isActive_ = false;
	if( engine_ ) {
		engine_->stopCapture();
		engine_.reset();
	}
	releaseBoundFrame();

	if( glInitialized_ ) {
		GLStateGuard guard;
		destroyRenderPipeline();
		glInitialized_ = false;
	}
	return FF_SUCCESS;
}

unsigned int MovikScreenCapture::Connect() {
	isActive_ = true;
	if( engine_ ) {
		engine_->refreshSourcesAsync( true );
		if( selectedSourceId_ != 0 ) {
			applyCaptureConfig();
		}
	}
	return FF_SUCCESS;
}

unsigned int MovikScreenCapture::Disconnect() {
	isActive_ = false;
	if( engine_ ) {
		// Immediately stop capture stream when clip is ejected so idle clips use 0% GPU/CPU.
		engine_->stopCapture();
	}
	return FF_SUCCESS;
}

bool MovikScreenCapture::compileRenderPipeline() {
	GLuint vs = compileShader( GL_VERTEX_SHADER, kVertexShaderSrc );
	if( vs == 0 ) {
		return false;
	}
	GLuint fs = compileShader( GL_FRAGMENT_SHADER, kFragmentShaderSrc );
	if( fs == 0 ) {
		glDeleteShader( vs );
		return false;
	}

	program_ = glCreateProgram();
	glAttachShader( program_, vs );
	glAttachShader( program_, fs );
	glLinkProgram( program_ );
	glDeleteShader( vs );
	glDeleteShader( fs );

	GLint linked = GL_FALSE;
	glGetProgramiv( program_, GL_LINK_STATUS, &linked );
	if( linked != GL_TRUE ) {
		char infoLog[ 512 ] = {};
		glGetProgramInfoLog( program_, sizeof( infoLog ), nullptr, infoLog );
		FFGLLog::LogToHost( ( std::string( "[MovikScreenCapture] Shader link error: " ) + infoLog ).c_str() );
		glDeleteProgram( program_ );
		program_ = 0;
		return false;
	}

	locCaptureTex_   = glGetUniformLocation( program_, "uCaptureTex" );
	locTexSize_      = glGetUniformLocation( program_, "uTexSize" );
	locViewportSize_ = glGetUniformLocation( program_, "uViewportSize" );
	locCrop_         = glGetUniformLocation( program_, "uCrop" );
	locFitMode_      = glGetUniformLocation( program_, "uFitMode" );
	locHasTexture_   = glGetUniformLocation( program_, "uHasTexture" );

	// Fullscreen triangle strip:
	// NDC (-1, -1) is bottom-left of Resolume output -> maps to IOSurface bottom-left UV (0, 1).
	// NDC (-1, +1) is top-left of Resolume output    -> maps to IOSurface top-left    UV (0, 0).
	static const GLfloat kQuadVertices[] = {
		// pos.x, pos.y, uv.x, uv.y
		-1.0f, -1.0f, 0.0f, 1.0f,
		 1.0f, -1.0f, 1.0f, 1.0f,
		-1.0f,  1.0f, 0.0f, 0.0f,
		 1.0f,  1.0f, 1.0f, 0.0f,
	};

	glGenVertexArrays( 1, &vao_ );
	glGenBuffers( 1, &vbo_ );
	glBindVertexArray( vao_ );
	glBindBuffer( GL_ARRAY_BUFFER, vbo_ );
	glBufferData( GL_ARRAY_BUFFER, sizeof( kQuadVertices ), kQuadVertices, GL_STATIC_DRAW );

	glEnableVertexAttribArray( 0 );
	glVertexAttribPointer( 0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof( GLfloat ), reinterpret_cast< const void* >( 0 ) );
	glEnableVertexAttribArray( 1 );
	glVertexAttribPointer( 1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof( GLfloat ),
	                       reinterpret_cast< const void* >( 2 * sizeof( GLfloat ) ) );

	glGenTextures( 1, &captureTex_ );
	glActiveTexture( GL_TEXTURE0 );
	glBindTexture( GL_TEXTURE_RECTANGLE, captureTex_ );
	glTexParameteri( GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_RECTANGLE, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_RECTANGLE, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );

	return true;
}

void MovikScreenCapture::destroyRenderPipeline() {
	if( captureTex_ != 0 ) {
		glDeleteTextures( 1, &captureTex_ );
		captureTex_ = 0;
	}
	if( vbo_ != 0 ) {
		glDeleteBuffers( 1, &vbo_ );
		vbo_ = 0;
	}
	if( vao_ != 0 ) {
		glDeleteVertexArrays( 1, &vao_ );
		vao_ = 0;
	}
	if( program_ != 0 ) {
		glDeleteProgram( program_ );
		program_ = 0;
	}
}

void MovikScreenCapture::releaseBoundFrame() {
	if( boundPixelBuffer_ != nullptr ) {
		CVPixelBufferRelease( boundPixelBuffer_ );
		boundPixelBuffer_ = nullptr;
	}
	boundWidth_      = 0;
	boundHeight_     = 0;
	hasValidTexture_ = false;
}

int MovikScreenCapture::selectedFpsValue() const {
	const int idx = static_cast< int >( std::lround( frameRateParam_ ) );
	if( idx <= 0 ) {
		return 30;
	}
	if( idx == 1 ) {
		return 60;
	}
	return 120;
}

void MovikScreenCapture::syncSourceDropdownFromEngine() {
	if( !engine_ ) {
		return;
	}

	const EngineSnapshot snap = engine_->getSnapshot();
	appliedListRev_           = snap.listRevision;

	const bool isDisplayMode = ( std::lround( captureModeParam_ ) == 1 );
	activeItems_             = isDisplayMode ? snap.displays : snap.windows;

	std::vector< std::string > names;
	std::vector< float > values;

	if( !snap.hasPermission ) {
		names.push_back( "[!] Enable Screen Recording for Arena in System Settings" );
		values.push_back( 0.0f );
		activeItems_.clear();
		selectedSourceId_ = 0;
		sourceIndexParam_ = 0.0f;
		SetParamElements( PT_SOURCE, std::move( names ), values, true );
		RaiseParamEvent( PT_SOURCE, FF_EVENT_FLAG_VALUE );
		return;
	}

	names.reserve( activeItems_.size() + 1 );
	values.reserve( activeItems_.size() + 1 );

	names.push_back( isDisplayMode ? "-- Select Display --" : "-- Select Window --" );
	values.push_back( 0.0f );

	int matchedIndex = 0;
	for( size_t i = 0; i < activeItems_.size(); ++i ) {
		names.push_back( activeItems_[ i ].label );
		values.push_back( static_cast< float >( i + 1 ) );
		if( selectedSourceId_ != 0 && activeItems_[ i ].id == selectedSourceId_ ) {
			matchedIndex = static_cast< int >( i + 1 );
		}
	}

	// If the user previously selected a numeric slot (e.g. loaded from a saved Resolume composition)
	// before the list arrived, resolve it once if in range.
	if( selectedSourceId_ == 0 ) {
		const int requestedIdx = static_cast< int >( std::lround( sourceIndexParam_ ) );
		if( requestedIdx >= 1 && static_cast< size_t >( requestedIdx ) <= activeItems_.size() ) {
			matchedIndex      = requestedIdx;
			selectedSourceId_ = activeItems_[ static_cast< size_t >( requestedIdx - 1 ) ].id;
			if( isActive_ ) {
				applyCaptureConfig();
			}
		}
	}

	const float newOptionVal = static_cast< float >( matchedIndex );
	const bool valueChanged  = ( std::abs( newOptionVal - sourceIndexParam_ ) > 0.01f );
	sourceIndexParam_        = newOptionVal;

	SetParamElements( PT_SOURCE, std::move( names ), values, true );
	if( valueChanged ) {
		RaiseParamEvent( PT_SOURCE, FF_EVENT_FLAG_VALUE );
	}
}

void MovikScreenCapture::applyCaptureConfig() {
	if( !engine_ || !isActive_ ) {
		return;
	}

	CaptureConfig cfg;
	cfg.mode       = ( std::lround( captureModeParam_ ) == 1 ) ? CaptureMode::Display : CaptureMode::Window;
	cfg.sourceId   = selectedSourceId_;
	cfg.showCursor = ( showCursorParam_ >= 0.5f );
	cfg.targetFps  = selectedFpsValue();

	const int resIdx = static_cast< int >( std::lround( resolutionParam_ ) );
	if( resIdx == 1 ) {
		cfg.resolutionMode = ResolutionMode::Retina2x;
	} else if( resIdx == 2 ) {
		cfg.resolutionMode = ResolutionMode::Cap1080p;
	} else {
		cfg.resolutionMode = ResolutionMode::Native1x;
	}

	engine_->startOrUpdateCapture( cfg );
}

FFResult MovikScreenCapture::ProcessOpenGL( ProcessOpenGLStruct* pGL ) {
	(void)pGL;
	if( !glInitialized_ || program_ == 0 ) {
		return FF_FAIL;
	}

	GLStateGuard guard;

	// Sync updated window/display dropdown safely on Resolume's thread.
	if( engine_ && engine_->getListRevision() != appliedListRev_ ) {
		syncSourceDropdownFromEngine();
	}

	// Non-blocking zero-copy IOSurface -> OpenGL texture binding.
	if( engine_ && selectedSourceId_ != 0 ) {
		CapturedFrame nextFrame;
		if( engine_->acquireLatestFrame( lastFrameSequence_, nextFrame ) ) {
			IOSurfaceRef surface = CVPixelBufferGetIOSurface( nextFrame.pixelBuffer );
			CGLContextObj cglCtx = CGLGetCurrentContext();

			if( surface != nullptr && cglCtx != nullptr && nextFrame.width > 0 && nextFrame.height > 0 ) {
				glActiveTexture( GL_TEXTURE0 );
				glBindTexture( GL_TEXTURE_RECTANGLE, captureTex_ );

				const CGLError cglErr = CGLTexImageIOSurface2D(
					cglCtx,
					GL_TEXTURE_RECTANGLE,
					GL_RGBA,
					static_cast< GLsizei >( nextFrame.width ),
					static_cast< GLsizei >( nextFrame.height ),
					GL_BGRA,
					GL_UNSIGNED_INT_8_8_8_8_REV,
					surface,
					0 );

				if( cglErr == kCGLNoError ) {
					releaseBoundFrame();
					boundPixelBuffer_  = nextFrame.pixelBuffer;
					boundWidth_        = nextFrame.width;
					boundHeight_       = nextFrame.height;
					lastFrameSequence_ = nextFrame.sequence;
					hasValidTexture_   = true;
				} else {
					CVPixelBufferRelease( nextFrame.pixelBuffer );
				}
			} else {
				CVPixelBufferRelease( nextFrame.pixelBuffer );
			}
		}
	}

	const bool holdLastFrame = ( std::lround( onSignalLostParam_ ) == 1 );
	const bool signalLost    = ( engine_ && engine_->isSignalLost() );
	const bool shouldShowTex = hasValidTexture_ && ( selectedSourceId_ != 0 ) && ( !signalLost || holdLastFrame );

	const float vpW = static_cast< float >( std::max< FFUInt32 >( 1, currentViewport.width ) );
	const float vpH = static_cast< float >( std::max< FFUInt32 >( 1, currentViewport.height ) );

	glDisable( GL_BLEND );
	glDisable( GL_DEPTH_TEST );
	glDisable( GL_CULL_FACE );
	glDisable( GL_SCISSOR_TEST );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

	glUseProgram( program_ );
	glActiveTexture( GL_TEXTURE0 );
	glBindTexture( GL_TEXTURE_RECTANGLE, shouldShowTex ? captureTex_ : 0 );

	glUniform1i( locCaptureTex_, 0 );
	glUniform2f( locTexSize_, static_cast< float >( boundWidth_ ), static_cast< float >( boundHeight_ ) );
	glUniform2f( locViewportSize_, vpW, vpH );
	glUniform4f( locCrop_, cropLeftParam_, cropRightParam_, cropTopParam_, cropBottomParam_ );
	glUniform1i( locFitMode_, static_cast< int >( std::lround( fitModeParam_ ) ) );
	glUniform1i( locHasTexture_, shouldShowTex ? 1 : 0 );

	glBindVertexArray( vao_ );
	glDrawArrays( GL_TRIANGLE_STRIP, 0, 4 );

	return FF_SUCCESS;
}

FFResult MovikScreenCapture::SetFloatParameter( unsigned int index, float value ) {
	switch( index ) {
	case PT_CAPTURE_MODE: {
		const float clamped = ( value >= 0.5f ) ? 1.0f : 0.0f;
		if( std::abs( clamped - captureModeParam_ ) > 0.01f ) {
			captureModeParam_ = clamped;
			selectedSourceId_ = 0;
			sourceIndexParam_ = 0.0f;
			if( engine_ ) {
				engine_->stopCapture();
				releaseBoundFrame();
				syncSourceDropdownFromEngine();
				engine_->refreshSourcesAsync( true );
			}
		}
		return FF_SUCCESS;
	}
	case PT_SOURCE: {
		sourceIndexParam_ = std::max( 0.0f, value );
		const int idx     = static_cast< int >( std::lround( sourceIndexParam_ ) );
		uint64_t newId    = 0;
		if( idx >= 1 && static_cast< size_t >( idx ) <= activeItems_.size() ) {
			newId = activeItems_[ static_cast< size_t >( idx - 1 ) ].id;
		}
		if( newId != selectedSourceId_ ) {
			selectedSourceId_ = newId;
			if( selectedSourceId_ == 0 ) {
				if( engine_ ) {
					engine_->stopCapture();
				}
				releaseBoundFrame();
			} else {
				applyCaptureConfig();
			}
		}
		return FF_SUCCESS;
	}
	case PT_REFRESH: {
		if( value > 0.0f && engine_ ) {
			engine_->refreshSourcesAsync( true );
		}
		return FF_SUCCESS;
	}
	case PT_SHOW_CURSOR: {
		const float clamped = ( value >= 0.5f ) ? 1.0f : 0.0f;
		if( std::abs( clamped - showCursorParam_ ) > 0.01f ) {
			showCursorParam_ = clamped;
			applyCaptureConfig();
		}
		return FF_SUCCESS;
	}
	case PT_FRAME_RATE: {
		const float clamped = std::max( 0.0f, std::min( 2.0f, std::round( value ) ) );
		if( std::abs( clamped - frameRateParam_ ) > 0.01f ) {
			frameRateParam_ = clamped;
			applyCaptureConfig();
		}
		return FF_SUCCESS;
	}
	case PT_RESOLUTION: {
		const float clamped = std::max( 0.0f, std::min( 2.0f, std::round( value ) ) );
		if( std::abs( clamped - resolutionParam_ ) > 0.01f ) {
			resolutionParam_ = clamped;
			applyCaptureConfig();
		}
		return FF_SUCCESS;
	}
	case PT_ON_SIGNAL_LOST: {
		onSignalLostParam_ = ( value >= 0.5f ) ? 1.0f : 0.0f;
		return FF_SUCCESS;
	}
	case PT_FIT_MODE: {
		fitModeParam_ = std::max( 0.0f, std::min( 2.0f, std::round( value ) ) );
		return FF_SUCCESS;
	}
	case PT_CROP_LEFT: {
		cropLeftParam_ = std::max( 0.0f, std::min( 0.49f, value ) );
		return FF_SUCCESS;
	}
	case PT_CROP_RIGHT: {
		cropRightParam_ = std::max( 0.0f, std::min( 0.49f, value ) );
		return FF_SUCCESS;
	}
	case PT_CROP_TOP: {
		cropTopParam_ = std::max( 0.0f, std::min( 0.49f, value ) );
		return FF_SUCCESS;
	}
	case PT_CROP_BOTTOM: {
		cropBottomParam_ = std::max( 0.0f, std::min( 0.49f, value ) );
		return FF_SUCCESS;
	}
	default:
		return FF_FAIL;
	}
}

float MovikScreenCapture::GetFloatParameter( unsigned int index ) {
	switch( index ) {
	case PT_CAPTURE_MODE:   return captureModeParam_;
	case PT_SOURCE:         return sourceIndexParam_;
	case PT_REFRESH:        return 0.0f;
	case PT_SHOW_CURSOR:    return showCursorParam_;
	case PT_FRAME_RATE:     return frameRateParam_;
	case PT_RESOLUTION:     return resolutionParam_;
	case PT_ON_SIGNAL_LOST: return onSignalLostParam_;
	case PT_FIT_MODE:       return fitModeParam_;
	case PT_CROP_LEFT:      return cropLeftParam_;
	case PT_CROP_RIGHT:     return cropRightParam_;
	case PT_CROP_TOP:       return cropTopParam_;
	case PT_CROP_BOTTOM:    return cropBottomParam_;
	default:                return 0.0f;
	}
}

} // namespace movik
