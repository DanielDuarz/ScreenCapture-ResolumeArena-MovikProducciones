#pragma once

#include <OpenGL/gl3.h>

namespace movik {

/// Strict RAII OpenGL 4.1 Core state guard.
/// Saves every GL state touched by the plugin and restores the exact prior
/// values on scope exit so Resolume Arena's host context (and FFGL 2.2
/// ValidateContextState) is never left dirty.
class GLStateGuard {
public:
	GLStateGuard() noexcept {
		glGetIntegerv( GL_CURRENT_PROGRAM, &prevProgram_ );
		glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &prevVao_ );
		glGetIntegerv( GL_ARRAY_BUFFER_BINDING, &prevArrayBuffer_ );
		glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &prevPixelUnpackBuffer_ );
		glGetIntegerv( GL_UNPACK_ALIGNMENT, &prevUnpackAlignment_ );
		glGetIntegerv( GL_UNPACK_ROW_LENGTH, &prevUnpackRowLength_ );
		glGetIntegerv( GL_ACTIVE_TEXTURE, &prevActiveTexture_ );

		glActiveTexture( GL_TEXTURE0 );
		glGetIntegerv( GL_TEXTURE_BINDING_2D, &prevTex2D0_ );
		glGetIntegerv( GL_TEXTURE_BINDING_RECTANGLE, &prevTexRect0_ );

		prevBlend_       = glIsEnabled( GL_BLEND );
		prevDepthTest_   = glIsEnabled( GL_DEPTH_TEST );
		prevCullFace_    = glIsEnabled( GL_CULL_FACE );
		prevScissorTest_ = glIsEnabled( GL_SCISSOR_TEST );
		glGetBooleanv( GL_COLOR_WRITEMASK, prevColorMask_ );
	}

	~GLStateGuard() noexcept {
		glUseProgram( static_cast< GLuint >( prevProgram_ ) );
		glBindVertexArray( static_cast< GLuint >( prevVao_ ) );
		glBindBuffer( GL_ARRAY_BUFFER, static_cast< GLuint >( prevArrayBuffer_ ) );
		glBindBuffer( GL_PIXEL_UNPACK_BUFFER, static_cast< GLuint >( prevPixelUnpackBuffer_ ) );
		glPixelStorei( GL_UNPACK_ALIGNMENT, prevUnpackAlignment_ );
		glPixelStorei( GL_UNPACK_ROW_LENGTH, prevUnpackRowLength_ );

		glActiveTexture( GL_TEXTURE0 );
		glBindTexture( GL_TEXTURE_2D, static_cast< GLuint >( prevTex2D0_ ) );
		glBindTexture( GL_TEXTURE_RECTANGLE, static_cast< GLuint >( prevTexRect0_ ) );
		glActiveTexture( static_cast< GLenum >( prevActiveTexture_ ) );

		setEnabled( GL_BLEND, prevBlend_ );
		setEnabled( GL_DEPTH_TEST, prevDepthTest_ );
		setEnabled( GL_CULL_FACE, prevCullFace_ );
		setEnabled( GL_SCISSOR_TEST, prevScissorTest_ );
		glColorMask( prevColorMask_[ 0 ], prevColorMask_[ 1 ], prevColorMask_[ 2 ], prevColorMask_[ 3 ] );
	}

	GLStateGuard( const GLStateGuard& )            = delete;
	GLStateGuard& operator=( const GLStateGuard& ) = delete;

private:
	static void setEnabled( GLenum cap, GLboolean enabled ) noexcept {
		if( enabled ) {
			glEnable( cap );
		} else {
			glDisable( cap );
		}
	}

	GLint prevProgram_            = 0;
	GLint prevVao_                = 0;
	GLint prevArrayBuffer_        = 0;
	GLint prevPixelUnpackBuffer_  = 0;
	GLint prevUnpackAlignment_    = 4;
	GLint prevUnpackRowLength_    = 0;
	GLint prevActiveTexture_      = GL_TEXTURE0;
	GLint prevTex2D0_             = 0;
	GLint prevTexRect0_           = 0;
	GLboolean prevBlend_          = GL_FALSE;
	GLboolean prevDepthTest_      = GL_FALSE;
	GLboolean prevCullFace_       = GL_FALSE;
	GLboolean prevScissorTest_    = GL_FALSE;
	GLboolean prevColorMask_[ 4 ] = { GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
};

} // namespace movik
