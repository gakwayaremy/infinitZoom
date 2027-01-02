#pragma once
#import <CoreImage/CoreImage.h>
#import <CoreVideo/CoreVideo.h>

enum {
    GRADE_BRIGHTNESS,
    GRADE_CONTRAST,
    GRADE_WARMTH,
    GRADE_COLOR,
    GRADE_SMOOTH,
    GRADE_VIGNETTE,
    GRADE_BLUR,
    GRADE_ZOOM,
    GRADE_ACROSS,
    GRADE_UP,
    GRADE_SIZE,
    GRADE_CORNERS,
    GRADE_OUTLINE,
    GRADE_MIRROR,
    GRADE_CARD_PRIVATE,
    GRADE_COUNT
};

typedef struct {
    double v[GRADE_COUNT];
} IZGrade;

@interface IZPainter : NSObject
- (void)use:(IZGrade)grade target:(CGSize)target;
- (CVPixelBufferRef)paint:(CVPixelBufferRef)frame CF_RETURNS_RETAINED;
@end
