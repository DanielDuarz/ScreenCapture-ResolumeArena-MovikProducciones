#pragma once

#include <CoreVideo/CoreVideo.h>
#include <FFGLSDK.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ScreenCaptureEngine.h"

namespace movik {

class MovikScreenCapture : public CFFGLPlugin {
public:
	MovikScreenCapture();
	~MovikScreenCapture() override;

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult DeInitGL() override;
	unsigned int Connect() override;
	unsigned int Disconnect() override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;

	FFResult SetFloatParameter( unsigned int index, float value ) override;
	float GetFloatParameter( unsigned int index ) override;
	FFResult SetTextParameter( unsigned int index, const char* value ) override;
	char* GetTextParameter( unsigned int index ) override;

private:
	void syncSourceDropdownFromEngine();
	void applyCaptureConfig();
	void updateStatusText( bool force = false );
	bool uploadFrameToTexture( const CapturedFrame& frame );
	bool compileRenderPipeline();
	void destroyRenderPipeline();
	int selectedFpsValue() const;

	std::unique_ptr< ScreenCaptureEngine > engine_;
	bool isActive_           = false;
	bool streamRequested_    = false;
	bool glInitialized_      = false;
	uint64_t appliedListRev_ = 0;

	// Current parameter state
	float captureModeParam_  = 0.0f; // 0 = Window, 1 = Display
	float sourceIndexParam_  = 0.0f; // 0 = None, 1..N = activeItems_[idx - 1]
	float showCursorParam_   = 0.0f; // 0 = Off, 1 = On
	float frameRateParam_    = 1.0f; // 0 = 30, 1 = 60, 2 = 120
	float resolutionParam_   = 0.0f; // 0 = Native (1x), 1 = Retina (2x), 2 = Cap 1080p
	float onSignalLostParam_ = 0.0f; // 0 = Clear (Transparent), 1 = Hold Last Frame
	float fitModeParam_      = 0.0f; // 0 = Fit, 1 = Fill, 2 = Stretch
	float cropLeftParam_     = 0.0f;
	float cropRightParam_    = 0.0f;
	float cropTopParam_      = 0.0f;
	float cropBottomParam_   = 0.0f;

	std::string statusText_ = "Idle - Select a source";
	std::chrono::steady_clock::time_point lastStatusUpdate_{};

	// Cached active list corresponding to current captureModeParam_
	std::vector< SourceItem > activeItems_;
	uint64_t selectedSourceId_ = 0;

	// Uploaded GL_TEXTURE_2D metadata
	uint32_t texWidth_          = 0;
	uint32_t texHeight_         = 0;
	uint64_t lastFrameSequence_ = 0;
	bool hasValidTexture_       = false;

	// Self-contained OpenGL 4.1 Core render objects
	GLuint program_    = 0;
	GLuint vao_        = 0;
	GLuint vbo_        = 0;
	GLuint captureTex_ = 0;

	GLint locCaptureTex_   = -1;
	GLint locTexSize_      = -1;
	GLint locViewportSize_ = -1;
	GLint locCrop_         = -1;
	GLint locFitMode_      = -1;
	GLint locHasTexture_   = -1;
};

} // namespace movik
