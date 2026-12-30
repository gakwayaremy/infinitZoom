#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import "stage.h"
#import <AVFoundation/AVFoundation.h>

static AVMutableComposition *strung_together(NSArray<IZPiece *> *pieces) {
    AVMutableComposition *film = [AVMutableComposition composition];
    AVMutableCompositionTrack *picture = [film addMutableTrackWithMediaType:AVMediaTypeVideo preferredTrackID:kCMPersistentTrackID_Invalid];
    NSMutableArray<AVMutableCompositionTrack *> *sounds = [NSMutableArray new];
    CMTime at = kCMTimeZero;
    for (IZPiece *piece in pieces) {
        AVURLAsset *asset = [AVURLAsset assetWithURL:piece.file];
        CMTime keep = CMTimeMinimum(CMTimeMakeWithSeconds(piece.keep, 600), asset.duration);
        if (CMTimeGetSeconds(keep) < 0.05) continue;
        AVAssetTrack *video = [asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
        if (!video) continue;
        CMTime shown = CMTimeMinimum(keep, CMTimeRangeGetEnd(video.timeRange));
        [picture insertTimeRange:CMTimeRangeMake(kCMTimeZero, shown) ofTrack:video atTime:at error:nil];
        NSArray<AVAssetTrack *> *heard = [asset tracksWithMediaType:AVMediaTypeAudio];
        for (NSUInteger i = 0; i < heard.count; i++) {
            if (i >= sounds.count) {
                [sounds addObject:[film addMutableTrackWithMediaType:AVMediaTypeAudio preferredTrackID:kCMPersistentTrackID_Invalid]];
            }
            CMTime length = CMTimeMinimum(keep, CMTimeRangeGetEnd(heard[i].timeRange));
            [sounds[i] insertTimeRange:CMTimeRangeMake(kCMTimeZero, length) ofTrack:heard[i] atTime:at error:nil];
        }
        at = CMTimeAdd(at, keep);
    }
    return film;
}

static void pump(AVAssetWriterInput *into, AVAssetReaderOutput *from, dispatch_group_t group, NSString *name, void (^reached)(double at)) {
    dispatch_group_enter(group);
    __block BOOL over = NO;
    [into requestMediaDataWhenReadyOnQueue:dispatch_queue_create(name.UTF8String, DISPATCH_QUEUE_SERIAL)
                                usingBlock:^{
                                    while (!over && into.readyForMoreMediaData) {
                                        CMSampleBufferRef sample = [from copyNextSampleBuffer];
                                        BOOL ok = sample && [into appendSampleBuffer:sample];
                                        if (ok && reached) reached(CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample)));
                                        if (sample) CFRelease(sample);
                                        if (ok) continue;
                                        over = YES;
                                        [into markAsFinished];
                                        dispatch_group_leave(group);
                                    }
                                }];
}

static NSDictionary *video_settings(CGSize size) {
    double rate = MIN(MAX(size.width * size.height * 6, 8e6), 45e6);
    return @{
        AVVideoCodecKey : AVVideoCodecTypeH264,
        AVVideoWidthKey : @(size.width),
        AVVideoHeightKey : @(size.height),
        AVVideoCompressionPropertiesKey : @{
            AVVideoAverageBitRateKey : @(rate),
            AVVideoProfileLevelKey : AVVideoProfileLevelH264HighAutoLevel,
            AVVideoExpectedSourceFrameRateKey : @60
        }
    };
}

static BOOL needs_no_work(NSArray<IZPiece *> *pieces) {
    if (pieces.count != 1) return NO;
    AVURLAsset *only = [AVURLAsset assetWithURL:pieces[0].file];
    BOOL whole = pieces[0].keep >= CMTimeGetSeconds(only.duration) - 0.05;
    return whole && [only tracksWithMediaType:AVMediaTypeAudio].count < 2;
}

void iz_join(NSArray<IZPiece *> *pieces, NSURL *out, void (^progress)(double part), void (^done)(NSString *problem)) {
    if (needs_no_work(pieces)) {
        NSError *error = nil;
        BOOL moved = [NSFileManager.defaultManager moveItemAtURL:pieces[0].file toURL:out error:&error];
        done(moved ? nil : error.localizedDescription);
        return;
    }
    AVMutableComposition *film = strung_together(pieces);
    AVAssetTrack *picture = [film tracksWithMediaType:AVMediaTypeVideo].firstObject;
    NSArray<AVAssetTrack *> *sounds = [film tracksWithMediaType:AVMediaTypeAudio];
    NSError *error = nil;
    AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:film error:&error];
    AVAssetWriter *writer = [AVAssetWriter assetWriterWithURL:out fileType:AVFileTypeMPEG4 error:&error];
    if (!reader || !writer || !picture.segments.count) {
        done(error.localizedDescription ?: @"There was nothing to save.");
        return;
    }
    BOOL one_take = pieces.count == 1;
    NSDictionary *plain = @{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)};
    AVAssetReaderTrackOutput *frames = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:picture outputSettings:one_take ? nil : plain];
    [reader addOutput:frames];
    AVAssetWriterInput *film_in = [AVAssetWriterInput
        assetWriterInputWithMediaType:AVMediaTypeVideo
                       outputSettings:one_take ? nil : video_settings(picture.naturalSize)
                     sourceFormatHint:one_take ? (__bridge CMFormatDescriptionRef)picture.formatDescriptions.firstObject : NULL];
    [writer addInput:film_in];
    AVAssetReaderAudioMixOutput *mixed = nil;
    AVAssetWriterInput *sound_in = nil;
    if (sounds.count) {
        mixed = [AVAssetReaderAudioMixOutput assetReaderAudioMixOutputWithAudioTracks:sounds
                                                                       audioSettings:@{
                                                                           AVFormatIDKey : @(kAudioFormatLinearPCM),
                                                                           AVSampleRateKey : @48000,
                                                                           AVNumberOfChannelsKey : @2
                                                                       }];
        [reader addOutput:mixed];
        sound_in = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio
                                                      outputSettings:@{
                                                          AVFormatIDKey : @(kAudioFormatMPEG4AAC),
                                                          AVSampleRateKey : @48000,
                                                          AVNumberOfChannelsKey : @2,
                                                          AVEncoderBitRateKey : @192000
                                                      }];
        [writer addInput:sound_in];
    }
    if (![reader startReading] || ![writer startWriting]) {
        done((reader.error ?: writer.error).localizedDescription);
        return;
    }
    [writer startSessionAtSourceTime:kCMTimeZero];
    dispatch_group_t group = dispatch_group_create();
    double length = CMTimeGetSeconds(film.duration);
    pump(film_in, frames, group, @"com.eligapris.infinitzoom.frames", ^(double at) {
        progress(at / length);
    });
    if (sound_in) pump(sound_in, mixed, group, @"com.eligapris.infinitzoom.sound", nil);
    dispatch_group_notify(group, dispatch_get_main_queue(), ^{
        if (reader.status == AVAssetReaderStatusFailed || writer.status == AVAssetWriterStatusFailed) {
            NSString *why = (reader.error ?: writer.error).localizedDescription;
            if (writer.status == AVAssetWriterStatusWriting) [writer cancelWriting];
            done(why ?: @"The file couldn't be written.");
            return;
        }
        [writer finishWritingWithCompletionHandler:^{
            NSString *problem = writer.status == AVAssetWriterStatusCompleted ? nil : (writer.error.localizedDescription ?: @"The file couldn't be written.");
            dispatch_async(dispatch_get_main_queue(), ^{
                done(problem);
            });
        }];
    });
}
