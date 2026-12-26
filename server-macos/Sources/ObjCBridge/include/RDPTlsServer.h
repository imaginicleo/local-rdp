#ifndef RDP_TLS_SERVER_H
#define RDP_TLS_SERVER_H

#import <Foundation/Foundation.h>
#include <stdint.h>
#include <stddef.h>

NS_ASSUME_NONNULL_BEGIN

@protocol RDPTlsServerDelegate <NSObject>
- (void)rdpSessionReadyWithWidth:(int)width height:(int)height scalePercent:(int)scalePercent codec:(int)codec;
- (void)rdpResizeRequestedWithWidth:(int)width height:(int)height scalePercent:(int)scalePercent;
- (void)rdpKeyEventWithScanCode:(uint16_t)scanCode extended:(BOOL)extended down:(BOOL)down;
- (void)rdpUnicodeEventWithUtf16Unit:(uint16_t)utf16Unit down:(BOOL)down;
- (void)rdpMouseMoveWithNormX:(float)normX normY:(float)normY;
- (void)rdpMouseButtonWithNormX:(float)normX normY:(float)normY button:(uint8_t)button down:(BOOL)down;
- (void)rdpMouseWheelWithNormX:(float)normX normY:(float)normY deltaX:(int32_t)deltaX deltaY:(int32_t)deltaY;
- (void)rdpClipboardTextReceived:(NSString *)utf8Text;
- (void)rdpRequestKeyframe;
- (void)rdpClientDisconnected;
- (void)rdpLog:(NSString *)message;
@end

/// Native macOS TLS + C++23 RDP Server (port 3389: NLA/CredSSP + TLS + MS-RDPEGFX HEVC420/AVC420 + CLIPRDR + RDPSND).
@interface RDPTlsServer : NSObject

@property (nonatomic, weak, nullable) id<RDPTlsServerDelegate> delegate;
@property (nonatomic, readonly) BOOL hasActiveClient;
@property (nonatomic, readonly) BOOL isAudioReady;
@property (nonatomic, readonly) int negotiatedCodec;

- (instancetype)initWithPort:(uint16_t)port
                    username:(NSString *)username
                    password:(NSString *)password
             codecPreference:(NSString *)codecPreference
                       quant:(uint8_t)quant
           maxInFlightFrames:(uint32_t)maxInFlightFrames
            hideClientCursor:(BOOL)hideClientCursor
                     p12Path:(NSString *)p12Path
                 p12Password:(NSString *)p12Password;

- (BOOL)start;
- (void)stop;
- (void)pushVideoAnnexB:(NSData *)annexB width:(int)width height:(int)height isKeyFrame:(BOOL)isKeyFrame codec:(int)codec;
- (void)pushClipboardText:(NSString *)utf8Text;
- (void)pushAudioPcm:(NSData *)pcmData;

@end

NS_ASSUME_NONNULL_END

#endif // RDP_TLS_SERVER_H
