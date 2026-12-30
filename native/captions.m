#import "stage.h"
#import <AVFoundation/AVFoundation.h>
#import <Speech/Speech.h>

@interface IZListener : NSObject
@property uint64_t token;
@property(strong) SFSpeechRecognizer *recognizer;
@property(strong) SFSpeechRecognitionTask *task;
@property(strong) NSURL *sound;
@property(strong) NSMutableArray<SFTranscriptionSegment *> *words;
@property BOOL done;
@end

static NSMutableSet<IZListener *> *g_listeners;

@implementation IZListener
- (void)closeWith:(double)ok text:(NSString *)text {
    if (self.done) return;
    self.done = YES;
    if (self.sound) [NSFileManager.defaultManager removeItemAtURL:self.sound error:nil];
    iz_emit_at(IZ_WORDS, self.token, 0, 0, ok, text);
    [g_listeners removeObject:self];
}
- (void)refuse:(NSString *)why {
    dispatch_async(dispatch_get_main_queue(), ^{
        [self closeWith:-1 text:why];
    });
}
- (void)keep:(SFTranscription *)heard {
    double end = self.words.lastObject ? self.words.lastObject.timestamp + self.words.lastObject.duration : -1;
    for (SFTranscriptionSegment *s in heard.segments) {
        if (s.timestamp >= end - 0.05) [self.words addObject:s];
    }
}
- (void)finish {
    if (!self.words.count) {
        [self closeWith:-1 text:@"No speech was heard in the recording."];
        return;
    }
    NSMutableArray *lines = [NSMutableArray new];
    for (SFTranscriptionSegment *s in self.words) {
        NSString *clean = [s.substring stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
        [lines addObject:[NSString stringWithFormat:@"%.3f\t%.3f\t%@", s.timestamp, s.duration, clean]];
    }
    [self closeWith:1 text:[lines componentsJoinedByString:@"\n"]];
}
- (void)listen {
    self.recognizer = [SFSpeechRecognizer new];
    if (!self.recognizer.supportsOnDeviceRecognition) {
        [self closeWith:-1 text:@"Captions need your language's dictation files. Turn on Dictation in System Settings, Keyboard, then record again."];
        return;
    }
    SFSpeechURLRecognitionRequest *request = [[SFSpeechURLRecognitionRequest alloc] initWithURL:self.sound];
    request.requiresOnDeviceRecognition = YES;
    request.addsPunctuation = YES;
    self.words = [NSMutableArray new];
    self.task = [self.recognizer recognitionTaskWithRequest:request
                                              resultHandler:^(SFSpeechRecognitionResult *result, NSError *error) {
                                                  if (result && (result.speechRecognitionMetadata || result.isFinal)) [self keep:result.bestTranscription];
                                                  if (error || result.isFinal) [self finish];
                                              }];
}
- (void)takeSoundFrom:(NSURL *)video {
    NSString *name = [NSString stringWithFormat:@"infinitzoom-%@.m4a", NSUUID.UUID.UUIDString];
    self.sound = [NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:name]];
    AVAssetExportSession *export = [AVAssetExportSession exportSessionWithAsset:[AVURLAsset assetWithURL:video]
                                                                     presetName:AVAssetExportPresetAppleM4A];
    export.outputURL = self.sound;
    export.outputFileType = AVFileTypeAppleM4A;
    [export exportAsynchronouslyWithCompletionHandler:^{
        BOOL ok = export.status == AVAssetExportSessionStatusCompleted;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (ok) {
                [self listen];
            } else {
                [self closeWith:-1 text:@"The recording's sound couldn't be read."];
            }
        });
    }];
}
@end

void iz_captions(const uint8_t *path, size_t len, uint64_t token) {
    IZListener *l = [IZListener new];
    l.token = token;
    if (!g_listeners) g_listeners = [NSMutableSet new];
    [g_listeners addObject:l];
    NSURL *video = [NSURL fileURLWithPath:iz_text(path, len)];
    if (!NSBundle.mainBundle.infoDictionary[@"NSSpeechRecognitionUsageDescription"]) {
        [l refuse:@"Captions work in the packaged app only."];
        return;
    }
    [SFSpeechRecognizer requestAuthorization:^(SFSpeechRecognizerAuthorizationStatus status) {
        if (status != SFSpeechRecognizerAuthorizationStatusAuthorized) {
            [l refuse:@"Speech recognition is off, so no captions were made. Turn it on in System Settings, Privacy & Security, Speech Recognition."];
            return;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            [l takeSoundFrom:video];
        });
    }];
}
