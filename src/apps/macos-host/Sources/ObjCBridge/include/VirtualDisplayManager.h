#ifndef VIRTUAL_DISPLAY_MANAGER_H
#define VIRTUAL_DISPLAY_MANAGER_H

#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#include "local_rdp_proto.h"

NS_ASSUME_NONNULL_BEGIN

@interface VirtualDisplayManager : NSObject

@property (nonatomic, readonly) CGDirectDisplayID displayID;
@property (nonatomic, readonly) uint32_t pixelWidth;
@property (nonatomic, readonly) uint32_t pixelHeight;
@property (nonatomic, readonly) uint32_t logicalWidth;
@property (nonatomic, readonly) uint32_t logicalHeight;
@property (nonatomic, readonly) uint32_t scaleFactor;
@property (nonatomic, readonly) double refreshRate;
@property (nonatomic, readonly) BOOL isActive;

+ (BOOL)isSupported;

/// Creates or recreates a virtual display with the requested backing pixel dimensions.
/// If scaleFactor == 2, dimensions are rounded to even numbers and logical points are halved.
- (BOOL)createOrUpdateWithPixelWidth:(uint32_t)pixelWidth
                         pixelHeight:(uint32_t)pixelHeight
                         scaleFactor:(uint32_t)scaleFactor
                         refreshRate:(double)refreshRate;

/// Creates or recreates a virtual display with explicit logical point dimensions and HiDPI (2x Retina) flag.
/// When hiDPI is YES, macOS renders at 2x backing resolution (e.g. 2048x1152 logical -> 4096x2304 Retina)
/// and registers common HiDPI modes so the user can also switch scaling in macOS System Settings.
- (BOOL)createOrUpdateWithLogicalWidth:(uint32_t)logicalWidth
                         logicalHeight:(uint32_t)logicalHeight
                                 hiDPI:(BOOL)hiDPI
                           refreshRate:(double)refreshRate;

- (void)destroy;

@end

/// Prevent macOS idle/display sleep while server is running.
@interface PowerAssertionGuard : NSObject
- (BOOL)acquireWithReason:(NSString *)reason;
- (void)releaseAssertion;
@end

NS_ASSUME_NONNULL_END

#endif // VIRTUAL_DISPLAY_MANAGER_H
