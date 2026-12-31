// Sends what the screen capture produces to an RTMP or RTMPS server.
#pragma once
#import <ScreenCaptureKit/ScreenCaptureKit.h>

@interface IZLive : NSObject <SCStreamOutput>
// Every sample buffer and the frame timer run on this queue.
@property(readonly) dispatch_queue_t queue;
// `broke` is called once, on the main queue, if the stream can't start or stops by itself.
- (instancetype)initWithURL:(NSString *)url width:(int)width height:(int)height broke:(void (^)(NSString *why))broke;
- (void)start;
- (void)stop;
@end
