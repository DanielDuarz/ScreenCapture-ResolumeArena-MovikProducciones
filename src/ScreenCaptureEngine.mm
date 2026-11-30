#import "ScreenCaptureEngine.h"

#import <CoreGraphics/CoreGraphics.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <os/lock.h>
#import <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <unordered_set>

namespace movik {

struct ScreenCaptureEngineImpl : public std::enable_shared_from_this< ScreenCaptureEngineImpl > {
	explicit ScreenCaptureEngineImpl( ScreenCaptureEngine::LogCallback logCb ) : logger( std::move( logCb ) ) {
		dispatch_queue_attr_t controlAttr = dispatch_queue_attr_make_with_qos_class(
			DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0 );
		controlQueue = dispatch_queue_create( "com.movik.screencapture.control", controlAttr );

		dispatch_queue_attr_t frameAttr = dispatch_queue_attr_make_with_qos_class(
			DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0 );
		sampleQueue = dispatch_queue_create( "com.movik.screencapture.frames", frameAttr );
	}

	~ScreenCaptureEngineImpl() {
		os_unfair_lock_lock( &frameLock );
		if( stagedBuffer != nullptr ) {
			CVPixelBufferRelease( stagedBuffer );
			stagedBuffer = nullptr;
		}
		os_unfair_lock_unlock( &frameLock );
	}

	void log( const std::string& msg ) {
		if( logger ) {
			logger( "[MovikScreenCapture] " + msg );
		}
	}

	void setStage( const std::string& stage ) {
		std::lock_guard< std::mutex > lk( stateMutex );
		streamStage = stage;
	}

	void setError( const std::string& err ) {
		{
			std::lock_guard< std::mutex > lk( stateMutex );
			lastError = err;
		}
		if( !err.empty() ) {
			log( err );
		}
	}

	// Helpers executed ONLY on controlQueue (CaptureConfig passed BY VALUE so Obj-C blocks copy safely!)
	void startStreamLocked( CaptureConfig cfg, uint64_t generation );
	void startStreamWithContentOnControlQueue( SCShareableContent* content, CaptureConfig cfg, uint64_t generation );
	void stopCurrentStreamOnControlQueue( void ( ^onStopped )( void ) );
	SCStreamConfiguration* buildStreamConfig( double logicalW, double logicalH, double backingScale, const CaptureConfig& cfg ) const;
	void scheduleDynamicResizeIfNeeded( double contentW, double contentH, double scaleFactor, uint64_t streamGen );

	ScreenCaptureEngine::LogCallback logger;
	dispatch_queue_t controlQueue = nullptr;
	dispatch_queue_t sampleQueue  = nullptr;

	// Lifetime & stream sequencing
	std::atomic< bool > alive{ true };
	std::atomic< bool > streamActive{ false };
	std::atomic< bool > signalLost{ false };
	std::atomic< bool > hasPermission{ true };
	std::atomic< bool > promptedPermission{ false };
	std::atomic< uint64_t > listRevision{ 0 };
	std::atomic< uint64_t > activeGeneration{ 0 };
	std::atomic< uint64_t > framesReceived{ 0 };
	std::atomic< uint64_t > callbacksReceived{ 0 };

	// Protected by stateMutex (metadata & source list)
	mutable std::mutex stateMutex;
	std::vector< SourceItem > windows;
	std::vector< SourceItem > displays;
	CaptureConfig currentConfig;
	std::string streamStage = "Idle";
	std::string lastError;

	// Protected by frameLock (ultra-fast pointer swap for unified-memory handoff)
	os_unfair_lock frameLock      = OS_UNFAIR_LOCK_INIT;
	CVPixelBufferRef stagedBuffer = nullptr;
	uint32_t stagedWidth          = 0;
	uint32_t stagedHeight         = 0;
	uint64_t stagedSequence       = 0;

	// Owned ONLY on controlQueue
	SCShareableContent* cachedContent = nil;
	SCStream* activeStream            = nil;
	id activeDelegate                 = nil;
	CaptureConfig runningConfig;
	double runningLogicalW            = 0.0;
	double runningLogicalH            = 0.0;
	double runningBackingScale        = 1.0;
	bool hasRunningStream             = false;
	std::chrono::steady_clock::time_point lastResizeUpdate{};
};

} // namespace movik

// -----------------------------------------------------------------------------
// Objective-C Delegate bridging ScreenCaptureKit callbacks to ScreenCaptureEngineImpl
// -----------------------------------------------------------------------------
@interface MovikSCStreamDelegate : NSObject < SCStreamOutput, SCStreamDelegate >
@property ( nonatomic, assign ) uint64_t streamGeneration;
- ( instancetype )initWithImpl:( std::weak_ptr< movik::ScreenCaptureEngineImpl > )impl
                    generation:( uint64_t )generation;
@end

@implementation MovikSCStreamDelegate {
	std::weak_ptr< movik::ScreenCaptureEngineImpl > _weakImpl;
}

- ( instancetype )initWithImpl:( std::weak_ptr< movik::ScreenCaptureEngineImpl > )impl
                    generation:( uint64_t )generation {
	self = [super init];
	if( self ) {
		_weakImpl         = std::move( impl );
		_streamGeneration = generation;
	}
	return self;
}

- ( void )stream:( SCStream* )stream
	didOutputSampleBuffer:( CMSampleBufferRef )sampleBuffer
	               ofType:( SCStreamOutputType )type {
	(void)stream;
	if( type != SCStreamOutputTypeScreen || sampleBuffer == nullptr || !CMSampleBufferIsValid( sampleBuffer ) ) {
		return;
	}

	auto impl = _weakImpl.lock();
	if( !impl || !impl->alive.load( std::memory_order_relaxed ) ) {
		return;
	}
	if( impl->activeGeneration.load( std::memory_order_relaxed ) != _streamGeneration ) {
		return;
	}

	const uint64_t cbCount = impl->callbacksReceived.fetch_add( 1, std::memory_order_relaxed ) + 1;

	// Inspect frame attachments: skip blank/suspended/stopped packets (they carry no frame).
	NSInteger statusValue  = -1;
	CFDictionaryRef dict   = nullptr;
	CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray( sampleBuffer, false );
	if( attachments != nullptr && CFArrayGetCount( attachments ) > 0 ) {
		dict = static_cast< CFDictionaryRef >( CFArrayGetValueAtIndex( attachments, 0 ) );
		if( dict != nullptr ) {
			CFTypeRef statusRef = CFDictionaryGetValue( dict, ( __bridge const void* )SCStreamFrameInfoStatus );
			if( statusRef != nullptr ) {
				statusValue = [( __bridge NSNumber* )statusRef integerValue];
			}
		}
	}

	CVPixelBufferRef pixelBuffer = CMSampleBufferGetImageBuffer( sampleBuffer );

	if( cbCount == 1 ) {
		impl->log( "First delegate callback: status=" + std::to_string( statusValue ) +
		           " hasPixelBuffer=" + ( pixelBuffer != nullptr ? "yes" : "no" ) );
	}

	if( statusValue == SCFrameStatusBlank ||
	    statusValue == SCFrameStatusSuspended ||
	    statusValue == SCFrameStatusStopped ) {
		return;
	}

	if( pixelBuffer == nullptr ) {
		return;
	}

	const uint32_t frameW = static_cast< uint32_t >( CVPixelBufferGetWidth( pixelBuffer ) );
	const uint32_t frameH = static_cast< uint32_t >( CVPixelBufferGetHeight( pixelBuffer ) );
	if( frameW == 0 || frameH == 0 ) {
		return;
	}

	// Retain pixelBuffer while staged for the GL thread; immediately release any older unconsumed frame
	// so we hold at most 1 staged frame (well under queueDepth = 5).
	CVPixelBufferRetain( pixelBuffer );

	CVPixelBufferRef oldBuffer = nullptr;
	os_unfair_lock_lock( &impl->frameLock );
	oldBuffer            = impl->stagedBuffer;
	impl->stagedBuffer   = pixelBuffer;
	impl->stagedWidth    = frameW;
	impl->stagedHeight   = frameH;
	impl->stagedSequence += 1;
	os_unfair_lock_unlock( &impl->frameLock );

	if( oldBuffer != nullptr ) {
		CVPixelBufferRelease( oldBuffer );
	}

	const uint64_t count = impl->framesReceived.fetch_add( 1, std::memory_order_relaxed ) + 1;
	impl->streamActive.store( true, std::memory_order_relaxed );
	impl->signalLost.store( false, std::memory_order_relaxed );

	if( count == 1 ) {
		impl->setError( "" );
		impl->setStage( "Live" );
		impl->log( "First frame received: " + std::to_string( frameW ) + "x" + std::to_string( frameH ) +
		           " bpr=" + std::to_string( CVPixelBufferGetBytesPerRow( pixelBuffer ) ) );
	}

	// Check whether a captured window was resized and smoothly adapt capture resolution.
	if( dict != nullptr ) {
		CFDictionaryRef rectDict = static_cast< CFDictionaryRef >(
			CFDictionaryGetValue( dict, ( __bridge const void* )SCStreamFrameInfoContentRect ) );
		if( rectDict != nullptr ) {
			CGRect contentRect = CGRectZero;
			if( CGRectMakeWithDictionaryRepresentation( rectDict, &contentRect ) &&
			    contentRect.size.width >= 32.0 && contentRect.size.height >= 32.0 ) {
				double scaleFactor = 1.0;
				CFTypeRef sfRef    = CFDictionaryGetValue( dict, ( __bridge const void* )SCStreamFrameInfoScaleFactor );
				if( sfRef != nullptr ) {
					scaleFactor = [( __bridge NSNumber* )sfRef doubleValue];
					if( scaleFactor < 1.0 ) {
						scaleFactor = 1.0;
					}
				}
				impl->scheduleDynamicResizeIfNeeded(
					contentRect.size.width, contentRect.size.height, scaleFactor, _streamGeneration );
			}
		}
	}
}

- ( void )stream:( SCStream* )stream didStopWithError:( NSError* )error {
	(void)stream;
	auto impl = _weakImpl.lock();
	if( !impl || !impl->alive.load( std::memory_order_relaxed ) ) {
		return;
	}

	const uint64_t gen = _streamGeneration;
	std::string errMsg = error ? std::string( [[error localizedDescription] UTF8String] ) : "stream stopped";

	dispatch_async( impl->controlQueue, ^{
		if( !impl->alive.load( std::memory_order_relaxed ) ) {
			return;
		}
		if( impl->activeGeneration.load( std::memory_order_relaxed ) != gen ) {
			return;
		}
		impl->activeStream     = nil;
		impl->activeDelegate   = nil;
		impl->hasRunningStream = false;
		impl->streamActive.store( false, std::memory_order_relaxed );
		impl->signalLost.store( true, std::memory_order_relaxed );
		impl->setStage( "Stopped" );
		impl->setError( "Stream stopped: " + errMsg );
	} );
}

@end

// -----------------------------------------------------------------------------
// Helper functions
// -----------------------------------------------------------------------------
namespace movik {
namespace {

bool isIgnoredSystemBundle( NSString* bundleId ) {
	if( bundleId == nil || bundleId.length == 0 ) {
		return false;
	}
	static const std::unordered_set< std::string > kIgnored = {
		"com.apple.dock",
		"com.apple.controlcenter",
		"com.apple.notificationcenterui",
		"com.apple.WindowManager",
		"com.apple.Spotlight",
		"com.apple.wallpaper.agent",
		"com.apple.loginwindow",
		"com.apple.ScreenSaver.Engine",
		"com.apple.systemuiserver",
		"com.apple.AccessibilityVisualsAgent",
		"com.apple.TextInputMenuAgent",
		"com.apple.TextInputSwitcher",
	};
	return kIgnored.count( std::string( [bundleId UTF8String] ) ) > 0;
}

std::string truncateUtf8Safe( const std::string& input, size_t maxBytes ) {
	if( input.size() <= maxBytes ) {
		return input;
	}
	if( maxBytes <= 3 ) {
		return input.substr( 0, maxBytes );
	}
	size_t cut = maxBytes - 3;
	while( cut > 0 && ( static_cast< unsigned char >( input[ cut ] ) & 0xC0 ) == 0x80 ) {
		--cut;
	}
	return input.substr( 0, cut ) + "...";
}

std::string sanitizeSingleLine( const std::string& s ) {
	std::string out;
	out.reserve( s.size() );
	bool lastSpace = false;
	for( char c : s ) {
		if( c == '\n' || c == '\r' || c == '\t' ) {
			c = ' ';
		}
		if( c == ' ' ) {
			if( !lastSpace && !out.empty() ) {
				out.push_back( ' ' );
			}
			lastSpace = true;
		} else {
			out.push_back( c );
			lastSpace = false;
		}
	}
	while( !out.empty() && out.back() == ' ' ) {
		out.pop_back();
	}
	return out;
}

double backingScaleForDisplay( CGDirectDisplayID displayId ) {
	double scale          = 1.0;
	CGDisplayModeRef mode = CGDisplayCopyDisplayMode( displayId );
	if( mode != nullptr ) {
		const size_t pixelW = CGDisplayModeGetPixelWidth( mode );
		const size_t pointW = CGDisplayModeGetWidth( mode );
		CGDisplayModeRelease( mode );
		if( pointW > 0 && pixelW >= pointW ) {
			scale = static_cast< double >( pixelW ) / static_cast< double >( pointW );
		}
	}
	return ( scale >= 1.0 ) ? scale : 1.0;
}

double backingScaleForRect( CGRect rect ) {
	CGDirectDisplayID displays[ 16 ];
	uint32_t displayCount = 0;
	if( CGGetDisplaysWithRect( rect, 16, displays, &displayCount ) == kCGErrorSuccess && displayCount > 0 ) {
		return backingScaleForDisplay( displays[ 0 ] );
	}
	return backingScaleForDisplay( CGMainDisplayID() );
}

std::string friendlyDisplayName( CGDirectDisplayID displayId, size_t index ) {
	if( CGDisplayIsBuiltin( displayId ) ) {
		return "Built-in Retina Display";
	}
	if( CGDisplayIsMain( displayId ) ) {
		return "Main External Display";
	}
	return "External Display " + std::to_string( index + 1 );
}

size_t clampEvenDim( double value, size_t minVal, size_t maxVal ) {
	double clamped = std::max( static_cast< double >( minVal ), std::min( value, static_cast< double >( maxVal ) ) );
	size_t iv      = static_cast< size_t >( std::llround( clamped ) );
	iv             = ( iv / 2 ) * 2;
	return std::max( minVal, iv );
}

} // namespace

// -----------------------------------------------------------------------------
// Impl methods (run on controlQueue)
// -----------------------------------------------------------------------------
SCStreamConfiguration* ScreenCaptureEngineImpl::buildStreamConfig(
	double logicalW, double logicalH, double backingScale, const CaptureConfig& cfg ) const {

	SCStreamConfiguration* scConfig = [[SCStreamConfiguration alloc] init];
	scConfig.pixelFormat            = kCVPixelFormatType_32BGRA;
	scConfig.colorSpaceName         = kCGColorSpaceSRGB;
	scConfig.showsCursor            = cfg.showCursor ? YES : NO;
	scConfig.capturesAudio          = NO;
	scConfig.queueDepth             = 5;
	scConfig.scalesToFit            = YES;

	const int fps                = std::max( 15, std::min( cfg.targetFps, 120 ) );
	scConfig.minimumFrameInterval = CMTimeMake( 1, fps );

	if( cfg.mode == CaptureMode::Window ) {
		if( @available( macOS 14.0, * ) ) {
			scConfig.ignoreShadowsSingleWindow = YES;
		}
	}

	double targetW = std::max( 64.0, logicalW );
	double targetH = std::max( 64.0, logicalH );

	switch( cfg.resolutionMode ) {
	case ResolutionMode::Retina2x: {
		const double s = std::max( 1.0, std::min( backingScale, 2.0 ) );
		targetW *= s;
		targetH *= s;
		const double maxDim = 3840.0;
		if( targetW > maxDim || targetH > maxDim ) {
			const double ratio = std::min( maxDim / targetW, maxDim / targetH );
			targetW *= ratio;
			targetH *= ratio;
		}
		break;
	}
	case ResolutionMode::Cap1080p: {
		if( targetW > 1920.0 || targetH > 1080.0 ) {
			const double ratio = std::min( 1920.0 / targetW, 1080.0 / targetH );
			targetW *= ratio;
			targetH *= ratio;
		}
		break;
	}
	case ResolutionMode::Native1x:
	default: {
		const double maxDim = 3840.0;
		if( targetW > maxDim || targetH > maxDim ) {
			const double ratio = std::min( maxDim / targetW, maxDim / targetH );
			targetW *= ratio;
			targetH *= ratio;
		}
		break;
	}
	}

	scConfig.width  = clampEvenDim( targetW, 64, 4096 );
	scConfig.height = clampEvenDim( targetH, 64, 4096 );
	return scConfig;
}

void ScreenCaptureEngineImpl::stopCurrentStreamOnControlQueue( void ( ^onStopped )( void ) ) {
	SCStream* streamToStop = activeStream;
	activeStream           = nil;
	activeDelegate         = nil;
	hasRunningStream       = false;
	streamActive.store( false, std::memory_order_relaxed );

	if( streamToStop == nil ) {
		if( onStopped ) {
			onStopped();
		}
		return;
	}

	if( onStopped == nil ) {
		[streamToStop stopCaptureWithCompletionHandler:nil];
		return;
	}

	dispatch_queue_t q = controlQueue;
	[streamToStop stopCaptureWithCompletionHandler:^( NSError* _Nullable error ) {
		(void)error;
		dispatch_async( q, onStopped );
	}];
}

void ScreenCaptureEngineImpl::startStreamWithContentOnControlQueue(
	SCShareableContent* content, CaptureConfig cfg, uint64_t generation ) {
	if( !alive.load( std::memory_order_relaxed ) ||
	    activeGeneration.load( std::memory_order_relaxed ) != generation ) {
		return;
	}

	SCContentFilter* filter = nil;
	double logicalW         = 1920.0;
	double logicalH         = 1080.0;
	double backingScale     = 1.0;

	if( cfg.mode == CaptureMode::Window ) {
		SCWindow* foundWindow = nil;
		for( SCWindow* w in content.windows ) {
			if( static_cast< uint64_t >( w.windowID ) == cfg.sourceId ) {
				foundWindow = w;
				break;
			}
		}
		if( foundWindow == nil ) {
			signalLost.store( true, std::memory_order_relaxed );
			setStage( "Window missing" );
			setError( "Window id=" + std::to_string( cfg.sourceId ) + " not found (press Refresh)" );
			return;
		}
		filter       = [[SCContentFilter alloc] initWithDesktopIndependentWindow:foundWindow];
		logicalW     = foundWindow.frame.size.width;
		logicalH     = foundWindow.frame.size.height;
		backingScale = backingScaleForRect( foundWindow.frame );
	} else {
		SCDisplay* foundDisplay = nil;
		for( SCDisplay* d in content.displays ) {
			if( static_cast< uint64_t >( d.displayID ) == cfg.sourceId ) {
				foundDisplay = d;
				break;
			}
		}
		if( foundDisplay == nil ) {
			signalLost.store( true, std::memory_order_relaxed );
			setStage( "Display missing" );
			setError( "Display id=" + std::to_string( cfg.sourceId ) + " not found (press Refresh)" );
			return;
		}
		filter       = [[SCContentFilter alloc] initWithDisplay:foundDisplay excludingWindows:@[]];
		logicalW     = static_cast< double >( foundDisplay.width );
		logicalH     = static_cast< double >( foundDisplay.height );
		backingScale = backingScaleForDisplay( foundDisplay.displayID );
	}

	SCStreamConfiguration* scConfig = buildStreamConfig( logicalW, logicalH, backingScale, cfg );
	const size_t capW               = scConfig.width;
	const size_t capH               = scConfig.height;

	std::weak_ptr< ScreenCaptureEngineImpl > weakSelf = shared_from_this();
	MovikSCStreamDelegate* delegate = [[MovikSCStreamDelegate alloc]
		initWithImpl:weakSelf
		  generation:generation];

	SCStream* stream = [[SCStream alloc] initWithFilter:filter
	                                      configuration:scConfig
	                                           delegate:delegate];
	if( stream == nil ) {
		signalLost.store( true, std::memory_order_relaxed );
		setStage( "Error" );
		setError( "Failed to allocate SCStream" );
		return;
	}

	NSError* addErr = nil;
	BOOL added      = [stream addStreamOutput:delegate
	                                     type:SCStreamOutputTypeScreen
	                       sampleHandlerQueue:sampleQueue
	                                    error:&addErr];
	if( !added ) {
		signalLost.store( true, std::memory_order_relaxed );
		setStage( "Error" );
		setError( std::string( "addStreamOutput failed: " ) +
		          ( addErr ? [[addErr localizedDescription] UTF8String] : "unknown" ) );
		return;
	}

	activeStream        = stream;
	activeDelegate      = delegate;
	runningConfig       = cfg;
	runningLogicalW     = logicalW;
	runningLogicalH     = logicalH;
	runningBackingScale = backingScale;
	hasRunningStream    = true;
	lastResizeUpdate    = std::chrono::steady_clock::now();

	setStage( "Starting SCStream..." );
	log( "Calling startCapture (" + std::to_string( capW ) + "x" +
	     std::to_string( capH ) + ", mode=" +
	     ( cfg.mode == CaptureMode::Display ? "Display" : "Window" ) +
	     ", id=" + std::to_string( cfg.sourceId ) + ")" );

	[stream startCaptureWithCompletionHandler:^( NSError* _Nullable startErr ) {
		auto self = weakSelf.lock();
		if( !self || !self->alive.load( std::memory_order_relaxed ) ) {
			[stream stopCaptureWithCompletionHandler:nil];
			return;
		}
		dispatch_async( self->controlQueue, ^{
			if( !self->alive.load( std::memory_order_relaxed ) ||
			    self->activeGeneration.load( std::memory_order_relaxed ) != generation ) {
				[stream stopCaptureWithCompletionHandler:nil];
				return;
			}
			if( startErr != nil ) {
				self->activeStream     = nil;
				self->activeDelegate   = nil;
				self->hasRunningStream = false;
				self->streamActive.store( false, std::memory_order_relaxed );
				self->signalLost.store( true, std::memory_order_relaxed );
				self->setStage( "Error" );
				self->setError( std::string( "startCapture failed: " ) +
				                [[startErr localizedDescription] UTF8String] );
			} else {
				self->streamActive.store( true, std::memory_order_relaxed );
				self->signalLost.store( false, std::memory_order_relaxed );
				if( self->framesReceived.load( std::memory_order_relaxed ) == 0 ) {
					self->setStage( "Stream started - waiting frame..." );
				}
				self->log( "SCStream started OK (" +
				           std::to_string( capW ) + "x" +
				           std::to_string( capH ) + ")" );
			}
		} );
	}];
}

void ScreenCaptureEngineImpl::startStreamLocked( CaptureConfig cfg, uint64_t generation ) {
	if( !alive.load( std::memory_order_relaxed ) ) {
		return;
	}
	if( activeGeneration.load( std::memory_order_relaxed ) != generation ) {
		return;
	}

	if( cfg.sourceId == 0 ) {
		stopCurrentStreamOnControlQueue( nil );
		signalLost.store( false, std::memory_order_relaxed );
		framesReceived.store( 0, std::memory_order_relaxed );
		callbacksReceived.store( 0, std::memory_order_relaxed );
		setStage( "Idle" );
		setError( "" );
		return;
	}

	// Fast path: same source is already streaming — update configuration live without restarting!
	if( hasRunningStream && activeStream != nil &&
	    runningConfig.mode == cfg.mode &&
	    runningConfig.sourceId == cfg.sourceId ) {
		if( runningConfig.showCursor == cfg.showCursor &&
		    runningConfig.targetFps == cfg.targetFps &&
		    runningConfig.resolutionMode == cfg.resolutionMode ) {
			return;
		}
		SCStreamConfiguration* updated = buildStreamConfig( runningLogicalW, runningLogicalH, runningBackingScale, cfg );
		runningConfig                  = cfg;
		[activeStream updateConfiguration:updated
		                completionHandler:^( NSError* _Nullable err ) {
			                (void)err;
		                }];
		return;
	}

	// Otherwise stop previous stream and start a fresh one for the new source.
	framesReceived.store( 0, std::memory_order_relaxed );
	callbacksReceived.store( 0, std::memory_order_relaxed );
	setError( "" );
	setStage( "Resolving source..." );

	const CaptureConfig cfgCopy                       = cfg;
	std::weak_ptr< ScreenCaptureEngineImpl > weakSelf = shared_from_this();
	stopCurrentStreamOnControlQueue( ^{
		auto self = weakSelf.lock();
		if( !self || !self->alive.load( std::memory_order_relaxed ) ) {
			return;
		}
		if( self->activeGeneration.load( std::memory_order_relaxed ) != generation ) {
			return;
		}

		// Fast path: reuse cached SCShareableContent immediately if it already contains our target!
		if( self->cachedContent != nil ) {
			bool foundInCache = false;
			if( cfgCopy.mode == CaptureMode::Window ) {
				for( SCWindow* w in self->cachedContent.windows ) {
					if( static_cast< uint64_t >( w.windowID ) == cfgCopy.sourceId ) {
						foundInCache = true;
						break;
					}
				}
			} else {
				for( SCDisplay* d in self->cachedContent.displays ) {
					if( static_cast< uint64_t >( d.displayID ) == cfgCopy.sourceId ) {
						foundInCache = true;
						break;
					}
				}
			}
			if( foundInCache ) {
				self->startStreamWithContentOnControlQueue( self->cachedContent, cfgCopy, generation );
				return;
			}
		}

		// Fallback: query fresh SCShareableContent asynchronously.
		self->setStage( "Querying macOS windows..." );
		[SCShareableContent
			getShareableContentExcludingDesktopWindows:YES
			                       onScreenWindowsOnly:NO
			                         completionHandler:^( SCShareableContent* _Nullable content, NSError* _Nullable error ) {
				                         auto innerSelf = weakSelf.lock();
				                         if( !innerSelf || !innerSelf->alive.load( std::memory_order_relaxed ) ) {
					                         return;
				                         }
				                         dispatch_async( innerSelf->controlQueue, ^{
					                         if( !innerSelf->alive.load( std::memory_order_relaxed ) ||
					                             innerSelf->activeGeneration.load( std::memory_order_relaxed ) != generation ) {
						                         return;
					                         }
					                         if( error != nil || content == nil ) {
						                         innerSelf->hasPermission.store( CGPreflightScreenCaptureAccess(), std::memory_order_relaxed );
						                         innerSelf->signalLost.store( true, std::memory_order_relaxed );
						                         innerSelf->setStage( "Error" );
						                         innerSelf->setError( std::string( "SCShareableContent error: " ) +
						                                              ( error ? [[error localizedDescription] UTF8String] : "nil content" ) );
						                         return;
					                         }
					                         innerSelf->cachedContent = content;
					                         innerSelf->hasPermission.store( true, std::memory_order_relaxed );
					                         innerSelf->startStreamWithContentOnControlQueue( content, cfgCopy, generation );
				                         } );
			                         }];
	} );
}

void ScreenCaptureEngineImpl::scheduleDynamicResizeIfNeeded(
	double contentW, double contentH, double scaleFactor, uint64_t streamGen ) {
	std::weak_ptr< ScreenCaptureEngineImpl > weakSelf = shared_from_this();
	dispatch_async( controlQueue, ^{
		auto self = weakSelf.lock();
		if( !self || !self->alive.load( std::memory_order_relaxed ) ) {
			return;
		}
		if( !self->hasRunningStream || self->activeStream == nil ||
		    self->activeGeneration.load( std::memory_order_relaxed ) != streamGen ||
		    self->runningConfig.mode != CaptureMode::Window ) {
			return;
		}

		const auto now = std::chrono::steady_clock::now();
		if( std::chrono::duration_cast< std::chrono::milliseconds >( now - self->lastResizeUpdate ).count() < 150 ) {
			return;
		}

		if( std::abs( contentW - self->runningLogicalW ) >= 4.0 ||
		    std::abs( contentH - self->runningLogicalH ) >= 4.0 ) {
			self->runningLogicalW     = contentW;
			self->runningLogicalH     = contentH;
			self->runningBackingScale = std::max( 1.0, scaleFactor );
			self->lastResizeUpdate    = now;

			SCStreamConfiguration* updated = self->buildStreamConfig(
				self->runningLogicalW, self->runningLogicalH, self->runningBackingScale, self->runningConfig );
			[self->activeStream updateConfiguration:updated completionHandler:nil];
		}
	} );
}

// -----------------------------------------------------------------------------
// Public ScreenCaptureEngine API
// -----------------------------------------------------------------------------
ScreenCaptureEngine::ScreenCaptureEngine( LogCallback logger )
	: impl_( std::make_shared< ScreenCaptureEngineImpl >( std::move( logger ) ) ) {}

ScreenCaptureEngine::~ScreenCaptureEngine() {
	if( !impl_ ) {
		return;
	}
	impl_->alive.store( false, std::memory_order_release );
	impl_->activeGeneration.fetch_add( 1, std::memory_order_acq_rel );

	auto implCopy = impl_;
	dispatch_sync( implCopy->controlQueue, ^{
		implCopy->stopCurrentStreamOnControlQueue( nil );
		implCopy->cachedContent = nil;
	} );
	dispatch_sync( implCopy->sampleQueue, ^{} );
}

void ScreenCaptureEngine::refreshSourcesAsync( bool promptPermissionIfNeeded ) {
	if( !impl_ || !impl_->alive.load( std::memory_order_relaxed ) ) {
		return;
	}

	const bool preflight = CGPreflightScreenCaptureAccess();
	if( !preflight ) {
		impl_->hasPermission.store( false, std::memory_order_relaxed );
		if( promptPermissionIfNeeded && !impl_->promptedPermission.exchange( true ) ) {
			CGRequestScreenCaptureAccess();
		}
		impl_->listRevision.fetch_add( 1, std::memory_order_acq_rel );
		return;
	}

	impl_->hasPermission.store( true, std::memory_order_relaxed );
	std::weak_ptr< ScreenCaptureEngineImpl > weakImpl = impl_;
	const pid_t selfPid                               = getpid();

	[SCShareableContent
		getShareableContentExcludingDesktopWindows:YES
		                       onScreenWindowsOnly:NO
		                         completionHandler:^( SCShareableContent* _Nullable content, NSError* _Nullable error ) {
			                         auto impl = weakImpl.lock();
			                         if( !impl || !impl->alive.load( std::memory_order_relaxed ) ) {
				                         return;
			                         }

			                         if( error != nil || content == nil ) {
				                         impl->hasPermission.store( CGPreflightScreenCaptureAccess(), std::memory_order_relaxed );
				                         impl->listRevision.fetch_add( 1, std::memory_order_acq_rel );
				                         return;
			                         }

			                         // Cache SCShareableContent on controlQueue for instant stream startup.
			                         dispatch_async( impl->controlQueue, ^{
				                         if( impl->alive.load( std::memory_order_relaxed ) ) {
					                         impl->cachedContent = content;
				                         }
			                         } );

			                         std::vector< SourceItem > newWindows;
			                         newWindows.reserve( content.windows.count );

			                         for( SCWindow* w in content.windows ) {
				                         if( w.windowLayer != 0 ) {
					                         continue;
				                         }
				                         if( w.frame.size.width < 64.0 || w.frame.size.height < 64.0 ) {
					                         continue;
				                         }
				                         SCRunningApplication* app = w.owningApplication;
				                         if( app == nil ) {
					                         continue;
				                         }
				                         if( app.processID == selfPid ) {
					                         continue;
				                         }
				                         if( isIgnoredSystemBundle( app.bundleIdentifier ) ) {
					                         continue;
				                         }

				                         std::string appName = app.applicationName
				                                                   ? sanitizeSingleLine( [app.applicationName UTF8String] )
				                                                   : "App";
				                         std::string title   = w.title
				                                                   ? sanitizeSingleLine( [w.title UTF8String] )
				                                                   : "";

				                         if( title.empty() && !w.isOnScreen ) {
					                         continue;
				                         }

				                         const int iw = static_cast< int >( std::llround( w.frame.size.width ) );
				                         const int ih = static_cast< int >( std::llround( w.frame.size.height ) );

				                         std::string baseLabel = title.empty()
				                                                     ? appName
				                                                     : ( appName + " - " + title );
				                         baseLabel = truncateUtf8Safe( baseLabel, 56 );
				                         baseLabel += " (" + std::to_string( iw ) + "x" + std::to_string( ih ) + ")";

				                         SourceItem item;
				                         item.id         = static_cast< uint64_t >( w.windowID );
				                         item.label      = std::move( baseLabel );
				                         item.width      = iw;
				                         item.height     = ih;
				                         item.isOnScreen = ( w.isOnScreen == YES );
				                         newWindows.push_back( std::move( item ) );
			                         }

			                         std::stable_sort( newWindows.begin(), newWindows.end(),
			                                           []( const SourceItem& a, const SourceItem& b ) {
				                                           if( a.isOnScreen != b.isOnScreen ) {
					                                           return a.isOnScreen > b.isOnScreen;
				                                           }
				                                           return a.label < b.label;
			                                           } );

			                         std::vector< SourceItem > newDisplays;
			                         newDisplays.reserve( content.displays.count );
			                         size_t dispIdx = 0;
			                         for( SCDisplay* d in content.displays ) {
				                         SourceItem item;
				                         item.id     = static_cast< uint64_t >( d.displayID );
				                         item.width  = static_cast< int >( d.width );
				                         item.height = static_cast< int >( d.height );
				                         item.label  = friendlyDisplayName( d.displayID, dispIdx ) +
				                                      " (" + std::to_string( item.width ) + "x" + std::to_string( item.height ) + ")";
				                         item.isOnScreen = true;
				                         newDisplays.push_back( std::move( item ) );
				                         ++dispIdx;
			                         }

			                         {
				                         std::lock_guard< std::mutex > lk( impl->stateMutex );
				                         impl->windows  = std::move( newWindows );
				                         impl->displays = std::move( newDisplays );
			                         }
			                         impl->hasPermission.store( true, std::memory_order_relaxed );
			                         impl->listRevision.fetch_add( 1, std::memory_order_acq_rel );
		                         }];
}

void ScreenCaptureEngine::startOrUpdateCapture( const CaptureConfig& config ) {
	if( !impl_ || !impl_->alive.load( std::memory_order_relaxed ) ) {
		return;
	}

	// Copy by value BEFORE capturing in Objective-C block (blocks capture C++ references by pointer!).
	const CaptureConfig cfgCopy = config;

	{
		std::lock_guard< std::mutex > lk( impl_->stateMutex );
		impl_->currentConfig = cfgCopy;
	}

	std::weak_ptr< ScreenCaptureEngineImpl > weakImpl = impl_;
	dispatch_async( impl_->controlQueue, ^{
		auto impl = weakImpl.lock();
		if( !impl || !impl->alive.load( std::memory_order_relaxed ) ) {
			return;
		}
		const bool sameRunningSource = impl->hasRunningStream && impl->activeStream != nil &&
		                               impl->runningConfig.mode == cfgCopy.mode &&
		                               impl->runningConfig.sourceId == cfgCopy.sourceId &&
		                               cfgCopy.sourceId != 0;
		const uint64_t gen = sameRunningSource
		                         ? impl->activeGeneration.load( std::memory_order_relaxed )
		                         : impl->activeGeneration.fetch_add( 1, std::memory_order_acq_rel ) + 1;
		impl->startStreamLocked( cfgCopy, gen );
	} );
}

void ScreenCaptureEngine::stopCapture() {
	if( !impl_ ) {
		return;
	}
	impl_->activeGeneration.fetch_add( 1, std::memory_order_acq_rel );
	std::weak_ptr< ScreenCaptureEngineImpl > weakImpl = impl_;
	dispatch_async( impl_->controlQueue, ^{
		auto impl = weakImpl.lock();
		if( !impl ) {
			return;
		}
		impl->stopCurrentStreamOnControlQueue( nil );
	} );
}

bool ScreenCaptureEngine::acquireLatestFrame( uint64_t lastSequence, CapturedFrame& outFrame ) {
	if( !impl_ ) {
		return false;
	}
	os_unfair_lock_lock( &impl_->frameLock );
	if( impl_->stagedBuffer == nullptr || impl_->stagedSequence == lastSequence ) {
		os_unfair_lock_unlock( &impl_->frameLock );
		return false;
	}

	outFrame.pixelBuffer = impl_->stagedBuffer;
	outFrame.width       = impl_->stagedWidth;
	outFrame.height      = impl_->stagedHeight;
	outFrame.sequence    = impl_->stagedSequence;
	impl_->stagedBuffer  = nullptr;
	os_unfair_lock_unlock( &impl_->frameLock );
	return true;
}

EngineSnapshot ScreenCaptureEngine::getSnapshot() const {
	EngineSnapshot snap;
	if( !impl_ ) {
		return snap;
	}
	snap.hasPermission     = impl_->hasPermission.load( std::memory_order_relaxed );
	snap.streamActive      = impl_->streamActive.load( std::memory_order_relaxed );
	snap.signalLost        = impl_->signalLost.load( std::memory_order_relaxed );
	snap.listRevision      = impl_->listRevision.load( std::memory_order_acquire );
	snap.framesReceived    = impl_->framesReceived.load( std::memory_order_relaxed );
	snap.callbacksReceived = impl_->callbacksReceived.load( std::memory_order_relaxed );
	{
		std::lock_guard< std::mutex > lk( impl_->stateMutex );
		snap.windows     = impl_->windows;
		snap.displays    = impl_->displays;
		snap.streamStage = impl_->streamStage;
		snap.lastError   = impl_->lastError;
	}
	return snap;
}

uint64_t ScreenCaptureEngine::getListRevision() const {
	return impl_ ? impl_->listRevision.load( std::memory_order_acquire ) : 0;
}

bool ScreenCaptureEngine::isStreamActive() const {
	return impl_ ? impl_->streamActive.load( std::memory_order_relaxed ) : false;
}

bool ScreenCaptureEngine::isSignalLost() const {
	return impl_ ? impl_->signalLost.load( std::memory_order_relaxed ) : false;
}

uint64_t ScreenCaptureEngine::getFramesReceived() const {
	return impl_ ? impl_->framesReceived.load( std::memory_order_relaxed ) : 0;
}

uint64_t ScreenCaptureEngine::getCallbacksReceived() const {
	return impl_ ? impl_->callbacksReceived.load( std::memory_order_relaxed ) : 0;
}

std::string ScreenCaptureEngine::getStreamStage() const {
	if( !impl_ ) {
		return "Idle";
	}
	std::lock_guard< std::mutex > lk( impl_->stateMutex );
	return impl_->streamStage;
}

std::string ScreenCaptureEngine::getLastError() const {
	if( !impl_ ) {
		return {};
	}
	std::lock_guard< std::mutex > lk( impl_->stateMutex );
	return impl_->lastError;
}

} // namespace movik
