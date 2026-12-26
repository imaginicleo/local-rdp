#import "VirtualDisplayManager.h"
#import <objc/runtime.h>
#import <objc/message.h>
#import <IOKit/pwr_mgt/IOPMLib.h>

// Forward declarations for private CoreGraphics virtual display classes
@interface CGVirtualDisplayMode : NSObject
@property (readonly, nonatomic) double refreshRate;
@property (readonly, nonatomic) unsigned int width;
@property (readonly, nonatomic) unsigned int height;
- (instancetype)initWithWidth:(unsigned int)width height:(unsigned int)height refreshRate:(double)refreshRate;
@end

@interface CGVirtualDisplaySettings : NSObject
@property (nonatomic, strong) NSArray<CGVirtualDisplayMode *> *modes;
@property (nonatomic) unsigned int hiDPI;
@end

@interface CGVirtualDisplayDescriptor : NSObject
@property (nonatomic, strong) dispatch_queue_t queue;
@property (nonatomic, copy) NSString *name;
@property (nonatomic) unsigned int maxPixelsWide;
@property (nonatomic) unsigned int maxPixelsHigh;
@property (nonatomic) CGSize sizeInMillimeters;
@property (nonatomic) unsigned int productID;
@property (nonatomic) unsigned int vendorID;
@property (nonatomic) unsigned int serialNum;
@property (nonatomic) CGPoint redPrimary;
@property (nonatomic) CGPoint greenPrimary;
@property (nonatomic) CGPoint bluePrimary;
@property (nonatomic) CGPoint whitePoint;
@property (nonatomic, copy, nullable) void (^terminationHandler)(id, id);
@end

@interface CGVirtualDisplay : NSObject
@property (readonly, nonatomic) CGDirectDisplayID displayID;
- (nullable instancetype)initWithDescriptor:(CGVirtualDisplayDescriptor *)descriptor;
- (BOOL)applySettings:(CGVirtualDisplaySettings *)settings;
@end

@implementation VirtualDisplayManager {
    id _virtualDisplay;
    dispatch_queue_t _queue;
}

+ (BOOL)isSupported {
    return NSClassFromString(@"CGVirtualDisplay") != nil &&
           NSClassFromString(@"CGVirtualDisplayDescriptor") != nil &&
           NSClassFromString(@"CGVirtualDisplaySettings") != nil &&
           NSClassFromString(@"CGVirtualDisplayMode") != nil;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _queue = dispatch_queue_create("com.localrdp.virtualdisplay", DISPATCH_QUEUE_SERIAL);
        _displayID = kCGNullDirectDisplay;
    }
    return self;
}

- (BOOL)isActive {
    return _virtualDisplay != nil && _displayID != kCGNullDirectDisplay;
}

- (BOOL)createOrUpdateWithPixelWidth:(uint32_t)pixelWidth
                         pixelHeight:(uint32_t)pixelHeight
                         scaleFactor:(uint32_t)scaleFactor
                         refreshRate:(double)refreshRate {
    uint32_t scale = (scaleFactor == 2) ? 2 : 1;
    uint32_t logW = (pixelWidth / scale) & ~1U;
    uint32_t logH = (pixelHeight / scale) & ~1U;
    return [self createOrUpdateWithLogicalWidth:logW
                                  logicalHeight:logH
                                          hiDPI:(scale == 2)
                                    refreshRate:refreshRate];
}

- (BOOL)createOrUpdateWithLogicalWidth:(uint32_t)logicalWidth
                         logicalHeight:(uint32_t)logicalHeight
                                 hiDPI:(BOOL)hiDPI
                           refreshRate:(double)refreshRate {
    if (![VirtualDisplayManager isSupported]) {
        NSLog(@"[VirtualDisplay] CGVirtualDisplay private classes not available");
        return NO;
    }

    uint32_t scale = hiDPI ? 2 : 1;
    uint32_t maxLogW = hiDPI ? 3840 : 7680;
    uint32_t maxLogH = hiDPI ? 2160 : 4320;
    uint32_t logW = logicalWidth < 640 ? 640 : (logicalWidth > maxLogW ? maxLogW : logicalWidth);
    uint32_t logH = logicalHeight < 480 ? 480 : (logicalHeight > maxLogH ? maxLogH : logicalHeight);
    logW &= ~1U;
    logH &= ~1U;

    uint32_t backingW = logW * scale;
    uint32_t backingH = logH * scale;
    double fps = (refreshRate >= 30.0 && refreshRate <= 240.0) ? refreshRate : 60.0;

    // Release existing virtual display first so descriptor maxPixels updates cleanly
    _virtualDisplay = nil;
    _displayID = kCGNullDirectDisplay;

    Class descCls = NSClassFromString(@"CGVirtualDisplayDescriptor");
    Class displayCls = NSClassFromString(@"CGVirtualDisplay");
    Class settingsCls = NSClassFromString(@"CGVirtualDisplaySettings");
    Class modeCls = NSClassFromString(@"CGVirtualDisplayMode");

    uint32_t maxPixW = hiDPI ? (backingW > 5120 ? backingW : 5120) : backingW;
    uint32_t maxPixH = hiDPI ? (backingH > 2880 ? backingH : 2880) : backingH;

    CGVirtualDisplayDescriptor *desc = [[descCls alloc] init];
    desc.queue = _queue;
    desc.name = @"LocalRDP Virtual Display";
    desc.maxPixelsWide = maxPixW;
    desc.maxPixelsHigh = maxPixH;
    // Physical size (~27" 16:9 feel) so macOS classifies it as a crisp desktop Retina display
    desc.sizeInMillimeters = CGSizeMake((double)logW * 0.29, (double)logH * 0.29);
    desc.productID = 0x1001;
    desc.vendorID = 0x1E6D;
    desc.serialNum = 0x20260001;
    // Standard sRGB primaries
    desc.redPrimary = CGPointMake(0.64, 0.33);
    desc.greenPrimary = CGPointMake(0.30, 0.60);
    desc.bluePrimary = CGPointMake(0.15, 0.06);
    desc.whitePoint = CGPointMake(0.3127, 0.3290);
    desc.terminationHandler = ^(id disp, id error) {
        NSLog(@"[VirtualDisplay] terminated: %@", error);
    };

    CGVirtualDisplay *disp = [[displayCls alloc] initWithDescriptor:desc];
    if (!disp) {
        NSLog(@"[VirtualDisplay] initWithDescriptor failed");
        return NO;
    }

    CGVirtualDisplaySettings *settings = [[settingsCls alloc] init];
    settings.hiDPI = hiDPI ? 1 : 0;

    // First mode is the default active mode; add common 16:9 HiDPI presets so user can tweak in System Settings
    NSMutableArray<CGVirtualDisplayMode *> *modes = [NSMutableArray array];
    NSMutableSet<NSString *> *seen = [NSMutableSet set];
    void (^addMode)(uint32_t, uint32_t, double) = ^(uint32_t mw, uint32_t mh, double mfps) {
        if (mw * scale > maxPixW || mh * scale > maxPixH) return;
        NSString *key = [NSString stringWithFormat:@"%ux%u@%.0f", mw, mh, mfps];
        if ([seen containsObject:key]) return;
        [seen addObject:key];
        CGVirtualDisplayMode *m = [[modeCls alloc] initWithWidth:mw height:mh refreshRate:mfps];
        if (m) [modes addObject:m];
    };

    addMode(logW, logH, fps);
    if (fps > 60.5) addMode(logW, logH, 60.0);

    if (hiDPI && logH > 0) {
        double aspect = (double)logW / (double)logH;
        if (aspect > 1.70 && aspect < 1.85) { // 16:9 family
            const uint32_t presets[][2] = {
                {2560, 1440},
                {2048, 1152},
                {1920, 1080},
                {1728, 972},
                {1600, 900},
                {1280, 720},
            };
            for (size_t i = 0; i < sizeof(presets) / sizeof(presets[0]); ++i) {
                addMode(presets[i][0], presets[i][1], fps);
            }
        }
    }
    settings.modes = modes;

    BOOL ok = [disp applySettings:settings];
    if (!ok) {
        NSLog(@"[VirtualDisplay] applySettings failed for logical %ux%u (backing %ux%u, hiDPI=%d, %.0fHz)",
              logW, logH, backingW, backingH, hiDPI ? 1 : 0, fps);
        return NO;
    }

    _virtualDisplay = disp;
    _displayID = disp.displayID;
    _pixelWidth = backingW;
    _pixelHeight = backingH;
    _logicalWidth = logW;
    _logicalHeight = logH;
    _scaleFactor = scale;
    _refreshRate = fps;

    NSLog(@"[VirtualDisplay] created displayID=%u logical=%ux%u backing=%ux%u hiDPI=%d modes=%lu %.0fHz",
          _displayID, logW, logH, backingW, backingH, hiDPI ? 1 : 0, (unsigned long)modes.count, fps);
    return YES;
}

- (void)destroy {
    _virtualDisplay = nil;
    _displayID = kCGNullDirectDisplay;
}

@end

@implementation PowerAssertionGuard {
    IOPMAssertionID _displayAssertionID;
    IOPMAssertionID _systemAssertionID;
    BOOL _active;
}

- (BOOL)acquireWithReason:(NSString *)reason {
    if (_active) return YES;
    IOReturn r1 = IOPMAssertionCreateWithName(
        kIOPMAssertionTypePreventUserIdleDisplaySleep,
        kIOPMAssertionLevelOn,
        (__bridge CFStringRef)reason,
        &_displayAssertionID
    );
    IOReturn r2 = IOPMAssertionCreateWithName(
        kIOPMAssertionTypePreventUserIdleSystemSleep,
        kIOPMAssertionLevelOn,
        (__bridge CFStringRef)reason,
        &_systemAssertionID
    );
    _active = (r1 == kIOReturnSuccess || r2 == kIOReturnSuccess);
    return _active;
}

- (void)releaseAssertion {
    if (_active) {
        if (_displayAssertionID) IOPMAssertionRelease(_displayAssertionID);
        if (_systemAssertionID) IOPMAssertionRelease(_systemAssertionID);
        _displayAssertionID = 0;
        _systemAssertionID = 0;
        _active = NO;
    }
}

- (void)dealloc {
    [self releaseAssertion];
}

@end
