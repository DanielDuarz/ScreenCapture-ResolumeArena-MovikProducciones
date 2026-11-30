#pragma once

#include <CoreVideo/CoreVideo.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace movik {

enum class CaptureMode : int {
	Window  = 0,
	Display = 1,
};

enum class ResolutionMode : int {
	Native1x = 0, // Logical window/display points (1x) — super crisp & low VRAM
	Retina2x = 1, // Native HiDPI backing pixels (up to 4K cap)
	Cap1080p = 2, // Aspect-preserving max 1920x1080 — ultra-safe for multi-layer shows
};

struct SourceItem {
	uint64_t id = 0;         // CGWindowID (Window mode) or CGDirectDisplayID (Display mode)
	std::string label;       // Human-readable name for Resolume dropdown
	int width  = 0;          // Logical width in points
	int height = 0;          // Logical height in points
	bool isOnScreen = true;
};

struct CaptureConfig {
	CaptureMode mode              = CaptureMode::Window;
	uint64_t sourceId             = 0;
	bool showCursor               = false;
	int targetFps                 = 60;
	ResolutionMode resolutionMode = ResolutionMode::Native1x;
};

struct CapturedFrame {
	// Retained CVPixelBufferRef (kCVPixelFormatType_32BGRA) in unified memory.
	// Ownership transfers to caller, which MUST call CVPixelBufferRelease when done.
	CVPixelBufferRef pixelBuffer = nullptr;
	uint32_t width               = 0;
	uint32_t height              = 0;
	uint64_t sequence            = 0;
};

struct EngineSnapshot {
	bool hasPermission         = true;
	bool streamActive          = false;
	bool signalLost            = false;
	uint64_t listRevision      = 0;
	uint64_t framesReceived    = 0;
	uint64_t callbacksReceived = 0;
	std::string streamStage;
	std::string lastError;
	std::vector< SourceItem > windows;
	std::vector< SourceItem > displays;
};

/// Asynchronous macOS ScreenCaptureKit engine.
/// All public methods are non-blocking and safe to call from Resolume's
/// OpenGL / UI thread without ever stalling the render loop.
class ScreenCaptureEngine {
public:
	using LogCallback = std::function< void( const std::string& ) >;

	explicit ScreenCaptureEngine( LogCallback logger = nullptr );
	~ScreenCaptureEngine();

	ScreenCaptureEngine( const ScreenCaptureEngine& )            = delete;
	ScreenCaptureEngine& operator=( const ScreenCaptureEngine& ) = delete;

	/// Requests an asynchronous refresh of open windows and connected displays.
	/// Never blocks the calling thread.
	void refreshSourcesAsync( bool promptPermissionIfNeeded = false );

	/// Starts or reconfigures capture asynchronously for the given configuration.
	/// If config.sourceId == 0, stops any active stream cleanly.
	void startOrUpdateCapture( const CaptureConfig& config );

	/// Stops any active capture stream asynchronously (non-blocking).
	void stopCapture();

	/// Non-blocking check for a newer captured frame.
	/// Returns true and populates `outFrame` (with a retained CVPixelBufferRef)
	/// only when a newer frame than `lastSequence` is available.
	bool acquireLatestFrame( uint64_t lastSequence, CapturedFrame& outFrame );

	/// Returns a thread-safe snapshot of discovered sources and engine status.
	EngineSnapshot getSnapshot() const;

	/// Fast non-blocking check whether source list revision changed.
	uint64_t getListRevision() const;

	/// Returns true if the stream is currently running and delivering frames.
	bool isStreamActive() const;

	/// Returns true if the last active stream stopped unexpectedly (e.g. window closed).
	bool isSignalLost() const;

	/// Total complete frames received on the current/recent stream.
	uint64_t getFramesReceived() const;

	/// Total delegate callbacks received on the current/recent stream.
	uint64_t getCallbacksReceived() const;

	/// Current lifecycle stage string for live UI feedback.
	std::string getStreamStage() const;

	/// Last diagnostic error message (empty if healthy).
	std::string getLastError() const;

private:
	std::shared_ptr< struct ScreenCaptureEngineImpl > impl_;
};

} // namespace movik
