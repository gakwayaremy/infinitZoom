#import "live.h"
#import <AVFoundation/AVFoundation.h>
#import <Network/Network.h>
#import <VideoToolbox/VideoToolbox.h>
#include <stdatomic.h>
#include "shared/rtmp.h"

enum { LIVE_FPS = 30, LIVE_VIDEO_KBPS = 6000, LIVE_AUDIO_KBPS = 160, RATE = 48000, BLOCK = 1024, RING = RATE * 4 };
static const size_t BACKLOG = 6 << 20;
static const double SOUND_LAG = 0.25;

// The connection, plain or TLS, as rtmp.c wants it: whole sends and receives that block.
static bool wire_send(void *with, const uint8_t *bytes, size_t n) {
    nw_connection_t line = (__bridge nw_connection_t)with;
    dispatch_data_t data = dispatch_data_create(bytes, n, nil, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block bool ok = false;
    nw_connection_send(line, data, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, false, ^(nw_error_t error) {
        ok = !error;
        dispatch_semaphore_signal(done);
    });
    return !dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) && ok;
}

static bool wire_receive(void *with, uint8_t *bytes, size_t n) {
    nw_connection_t line = (__bridge nw_connection_t)with;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block bool ok = false;
    nw_connection_receive(line, (uint32_t)n, (uint32_t)n, ^(dispatch_data_t content, nw_content_context_t context, bool complete, nw_error_t error) {
        if (content && dispatch_data_get_size(content) == n) {
            dispatch_data_apply(content, ^bool(dispatch_data_t region, size_t offset, const void *from, size_t size) {
                memcpy(bytes + offset, from, size);
                return true;
            });
            ok = true;
        }
        dispatch_semaphore_signal(done);
    });
    // No time limit: a server says little while a stream runs. Cancelling the connection ends the wait.
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    return ok;
}

@implementation IZLive {
    NSString *_url;
    int _width, _height;
    void (^_broke)(NSString *);
    nw_connection_t _line;
    IZRtmp *_rtmp;
    dispatch_queue_t _sending;
    dispatch_source_t _timer;
    VTCompressionSessionRef _video;
    CVPixelBufferRef _latest;
    AVAudioConverter *_aac;
    AVAudioFormat *_plain;
    AVAudioConverter *_from[2];
    float _mix[2][RING];
    double _began;
    int64_t _mixed, _videoFrames;
    atomic_bool _ready, _over, _resync;
    atomic_size_t _waiting;
    bool _described;
}

- (instancetype)initWithURL:(NSString *)url width:(int)width height:(int)height broke:(void (^)(NSString *))broke {
    self = [super init];
    _url = [url copy];
    _width = width;
    _height = height;
    _broke = [broke copy];
    _queue = dispatch_queue_create("com.eligapris.infinitzoom.live", DISPATCH_QUEUE_SERIAL);
    _sending = dispatch_queue_create("com.eligapris.infinitzoom.live.send", DISPATCH_QUEUE_SERIAL);
    _plain = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:RATE channels:2];
    return self;
}

- (void)fail:(NSString *)why {
    if (atomic_exchange(&_over, true)) return;
    void (^broke)(NSString *) = _broke;
    dispatch_async(dispatch_get_main_queue(), ^{
        broke(why);
    });
}

- (bool)prepareEncoders {
    if (VTCompressionSessionCreate(NULL, _width, _height, kCMVideoCodecType_H264, NULL, NULL, NULL, NULL, NULL, &_video) != noErr) return false;
    NSDictionary *wanted = @{
        (id)kVTCompressionPropertyKey_RealTime : @YES,
        (id)kVTCompressionPropertyKey_ProfileLevel : (id)kVTProfileLevel_H264_High_AutoLevel,
        (id)kVTCompressionPropertyKey_AverageBitRate : @(LIVE_VIDEO_KBPS * 1000),
        (id)kVTCompressionPropertyKey_DataRateLimits : @[ @(LIVE_VIDEO_KBPS * 1000 / 8), @1 ],
        (id)kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration : @2,
        (id)kVTCompressionPropertyKey_AllowFrameReordering : @NO,
        (id)kVTCompressionPropertyKey_ExpectedFrameRate : @(LIVE_FPS),
    };
    VTSessionSetProperties(_video, (__bridge CFDictionaryRef)wanted);
    AudioStreamBasicDescription packed = {.mSampleRate = RATE, .mFormatID = kAudioFormatMPEG4AAC, .mChannelsPerFrame = 2, .mFramesPerPacket = BLOCK};
    AVAudioFormat *aac = [[AVAudioFormat alloc] initWithStreamDescription:&packed];
    _aac = [[AVAudioConverter alloc] initFromFormat:_plain toFormat:aac];
    _aac.bitRate = LIVE_AUDIO_KBPS * 1000;
    return _aac != nil;
}

- (void)start {
    dispatch_async(_sending, ^{
        IZAddress to;
        if (!iz_rtmp_address(self->_url.UTF8String, &to)) return [self fail:@"That stream address isn't complete. Check the server and key."];
        if (![self prepareEncoders]) return [self fail:@"This Mac's video encoder couldn't start."];
        nw_endpoint_t where = nw_endpoint_create_host(to.host, [NSString stringWithFormat:@"%d", to.port].UTF8String);
        nw_parameters_t how = nw_parameters_create_secure_tcp(to.tls ? NW_PARAMETERS_DEFAULT_CONFIGURATION : NW_PARAMETERS_DISABLE_PROTOCOL,
                                                              NW_PARAMETERS_DEFAULT_CONFIGURATION);
        self->_line = nw_connection_create(where, how);
        dispatch_semaphore_t settled = dispatch_semaphore_create(0);
        __block bool up = false;
        nw_connection_set_queue(self->_line, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0));
        nw_connection_set_state_changed_handler(self->_line, ^(nw_connection_state_t state, nw_error_t error) {
            if (state == nw_connection_state_ready) up = true;
            if (state == nw_connection_state_ready || state == nw_connection_state_failed || state == nw_connection_state_waiting) dispatch_semaphore_signal(settled);
        });
        nw_connection_start(self->_line);
        if (dispatch_semaphore_wait(settled, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) || !up) {
            return [self fail:@"The site couldn't be reached. Check your network and the server address."];
        }
        // The whole exchange gets a limit, since receive has none of its own.
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            if (!atomic_load(&self->_ready) && !atomic_load(&self->_over)) nw_connection_cancel(self->_line);
        });
        self->_rtmp = iz_rtmp_new((IZWire){wire_send, wire_receive, (__bridge void *)self->_line});
        const char *why = iz_rtmp_publish(self->_rtmp, &to);
        if (why) return [self fail:@(why)];
        if (!iz_rtmp_about(self->_rtmp, self->_width, self->_height, LIVE_FPS, LIVE_VIDEO_KBPS, LIVE_AUDIO_KBPS) || !iz_rtmp_audio_setup(self->_rtmp)) {
            return [self fail:@"The connection to the site dropped."];
        }
        atomic_store(&self->_ready, true);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            iz_rtmp_listen(self->_rtmp);
            if (!atomic_load(&self->_over)) [self fail:@"The site closed the stream."];
        });
    });
    _timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _queue);
    dispatch_source_set_timer(_timer, DISPATCH_TIME_NOW, NSEC_PER_SEC / LIVE_FPS, NSEC_PER_SEC / 200);
    __weak IZLive *weak = self;
    dispatch_source_set_event_handler(_timer, ^{
        [weak beat];
    });
    dispatch_resume(_timer);
}

static double host_seconds(void) { return CMTimeGetSeconds(CMClockGetTime(CMClockGetHostTimeClock())); }

// A still board produces no new frames, so the last one is sent again to keep the stream steady.
- (void)beat {
    if (!atomic_load(&_ready) || atomic_load(&_over) || !_latest) return;
    double now = host_seconds();
    if (!_began) _began = now;
    [self encodeSoundUpTo:now - SOUND_LAG];
    int64_t at = (int64_t)((now - _began) * 1000);
    bool force = atomic_load(&_resync) && atomic_load(&_waiting) < BACKLOG / 2;
    NSDictionary *ask = force ? @{(id)kVTEncodeFrameOptionKey_ForceKeyFrame : @YES} : nil;
    VTCompressionSessionEncodeFrameWithOutputHandler(_video, _latest, CMTimeMake(at, 1000), kCMTimeInvalid, (__bridge CFDictionaryRef)ask, NULL,
                                                     ^(OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
                                                         if (status == noErr && sample) [self sendPicture:sample at:(uint32_t)at];
                                                     });
}

- (void)queueBytes:(size_t)n send:(bool (^)(void))send {
    atomic_fetch_add(&_waiting, n);
    dispatch_async(_sending, ^{
        atomic_fetch_sub(&self->_waiting, n);
        if (atomic_load(&self->_over)) return;
        if (!send()) [self fail:@"The connection to the site dropped."];
    });
}

- (void)sendPicture:(CMSampleBufferRef)sample at:(uint32_t)ms {
    CFArrayRef notes = CMSampleBufferGetSampleAttachmentsArray(sample, false);
    bool key = !notes || !CFDictionaryContainsKey(CFArrayGetValueAtIndex(notes, 0), kCMSampleAttachmentKey_NotSync);
    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
    size_t n = CMBlockBufferGetDataLength(block);
    // On a slow line, frames are skipped until the next key frame so the picture stays whole.
    if (atomic_load(&_waiting) > BACKLOG) atomic_store(&_resync, true);
    if (atomic_load(&_resync)) {
        if (!key || atomic_load(&_waiting) > BACKLOG / 2) return;
        atomic_store(&_resync, false);
    }
    NSMutableData *units = [NSMutableData dataWithLength:n];
    CMBlockBufferCopyDataBytes(block, 0, n, units.mutableBytes);
    NSData *sps = nil, *pps = nil;
    if (key) {
        CMFormatDescriptionRef shape = CMSampleBufferGetFormatDescription(sample);
        const uint8_t *bytes = NULL;
        size_t size = 0;
        if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(shape, 0, &bytes, &size, NULL, NULL) == noErr) sps = [NSData dataWithBytes:bytes length:size];
        if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(shape, 1, &bytes, &size, NULL, NULL) == noErr) pps = [NSData dataWithBytes:bytes length:size];
    }
    [self queueBytes:n send:^bool {
        if (!self->_described) {
            if (!sps || !pps) return true;
            if (!iz_rtmp_video_setup(self->_rtmp, sps.bytes, sps.length, pps.bytes, pps.length)) return false;
            self->_described = true;
        }
        return iz_rtmp_video(self->_rtmp, units.bytes, units.length, key, ms);
    }];
}

// The computer's sound and the microphone arrive separately and are added together on one timeline.
- (void)hear:(CMSampleBufferRef)sample source:(int)source {
    if (!_began) return;
    CMAudioFormatDescriptionRef shape = CMSampleBufferGetFormatDescription(sample);
    AVAudioFrameCount frames = (AVAudioFrameCount)CMSampleBufferGetNumSamples(sample);
    if (!shape || !frames) return;
    AVAudioFormat *theirs = [[AVAudioFormat alloc] initWithCMAudioFormatDescription:shape];
    AVAudioPCMBuffer *in = [[AVAudioPCMBuffer alloc] initWithPCMFormat:theirs frameCapacity:frames];
    in.frameLength = frames;
    if (CMSampleBufferCopyPCMDataIntoAudioBufferList(sample, 0, (int32_t)frames, in.mutableAudioBufferList) != noErr) return;
    if (!_from[source] || ![_from[source].inputFormat isEqual:theirs]) _from[source] = [[AVAudioConverter alloc] initFromFormat:theirs toFormat:_plain];
    AVAudioFrameCount room = (AVAudioFrameCount)(frames * RATE / theirs.sampleRate) + 64;
    AVAudioPCMBuffer *out = [[AVAudioPCMBuffer alloc] initWithPCMFormat:_plain frameCapacity:room];
    __block bool given = false;
    NSError *error = nil;
    [_from[source] convertToBuffer:out error:&error withInputFromBlock:^AVAudioBuffer *(AVAudioPacketCount count, AVAudioConverterInputStatus *status) {
        *status = given ? AVAudioConverterInputStatus_NoDataNow : AVAudioConverterInputStatus_HaveData;
        AVAudioBuffer *next = given ? nil : in;
        given = true;
        return next;
    }];
    int64_t at = (int64_t)((CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample)) - _began) * RATE);
    for (AVAudioFrameCount i = 0; i < out.frameLength; i++) {
        int64_t place = at + i;
        if (place < _mixed || place >= _mixed + RING) continue;
        for (int c = 0; c < 2; c++) _mix[c][place % RING] += out.floatChannelData[c][i];
    }
}

- (void)encodeSoundUpTo:(double)until {
    while (_mixed + BLOCK <= (int64_t)((until - _began) * RATE)) {
        AVAudioPCMBuffer *in = [[AVAudioPCMBuffer alloc] initWithPCMFormat:_plain frameCapacity:BLOCK];
        in.frameLength = BLOCK;
        for (int i = 0; i < BLOCK; i++) {
            for (int c = 0; c < 2; c++) {
                float *held = &_mix[c][(_mixed + i) % RING];
                in.floatChannelData[c][i] = fmaxf(-1, fminf(1, *held));
                *held = 0;
            }
        }
        uint32_t ms = (uint32_t)(_mixed * 1000 / RATE);
        _mixed += BLOCK;
        AVAudioCompressedBuffer *out = [[AVAudioCompressedBuffer alloc] initWithFormat:_aac.outputFormat packetCapacity:8 maximumPacketSize:_aac.maximumOutputPacketSize];
        __block bool given = false;
        NSError *error = nil;
        [_aac convertToBuffer:out error:&error withInputFromBlock:^AVAudioBuffer *(AVAudioPacketCount count, AVAudioConverterInputStatus *status) {
            *status = given ? AVAudioConverterInputStatus_NoDataNow : AVAudioConverterInputStatus_HaveData;
            AVAudioBuffer *next = given ? nil : in;
            given = true;
            return next;
        }];
        for (AVAudioPacketCount p = 0; p < out.packetCount; p++) {
            AudioStreamPacketDescription d = out.packetDescriptions[p];
            NSData *packet = [NSData dataWithBytes:(const uint8_t *)out.data + d.mStartOffset length:d.mDataByteSize];
            [self queueBytes:packet.length send:^bool {
                return iz_rtmp_audio(self->_rtmp, packet.bytes, packet.length, ms);
            }];
        }
    }
}

- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)sample ofType:(SCStreamOutputType)type {
    if (atomic_load(&_over) || !CMSampleBufferIsValid(sample)) return;
    if (type == SCStreamOutputTypeScreen) {
        CVPixelBufferRef picture = CMSampleBufferGetImageBuffer(sample);
        if (!picture) return;
        CVPixelBufferRetain(picture);
        CVPixelBufferRelease(_latest);
        _latest = picture;
    } else {
        [self hear:sample source:type == SCStreamOutputTypeAudio ? 0 : 1];
    }
}

- (void)stop {
    bool was = atomic_exchange(&_over, true);
    if (_timer) dispatch_source_cancel(_timer);
    _timer = nil;
    // The goodbye is skipped on a line that has already failed, which would only wait to time out.
    nw_connection_t line = _line;
    dispatch_async(_sending, ^{
        if (!was && atomic_load(&self->_ready)) iz_rtmp_goodbye(self->_rtmp);
        if (line) nw_connection_cancel(line);
    });
    if (was && line) nw_connection_cancel(line);
}

- (void)dealloc {
    if (_video) {
        VTCompressionSessionInvalidate(_video);
        CFRelease(_video);
    }
    CVPixelBufferRelease(_latest);
    // The listening thread may still be inside a receive on this, so it is left for the process to reclaim.
}
@end
