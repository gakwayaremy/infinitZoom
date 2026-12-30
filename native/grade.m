#import "grade.h"
#import <Vision/Vision.h>

@interface IZPainter ()
@property(strong) CIContext *context;
@property(strong) VNGeneratePersonSegmentationRequest *person;
@property(strong) VNSequenceRequestHandler *finder;
@property CVPixelBufferPoolRef pool;
@property CGSize poolSize;
@property CGColorSpaceRef space;
@end

@implementation IZPainter {
    IZGrade _grade;
    CGSize _target;
}

- (instancetype)init {
    self = [super init];
    _context = [CIContext contextWithOptions:@{kCIContextCacheIntermediates : @NO}];
    _space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    _person = [VNGeneratePersonSegmentationRequest new];
    _person.qualityLevel = VNGeneratePersonSegmentationRequestQualityLevelBalanced;
    _person.outputPixelFormat = kCVPixelFormatType_OneComponent8;
    _finder = [VNSequenceRequestHandler new];
    return self;
}

- (void)dealloc {
    CVPixelBufferPoolRelease(_pool);
    CGColorSpaceRelease(_space);
}

- (void)use:(IZGrade)grade target:(CGSize)target {
    @synchronized(self) {
        _grade = grade;
        _target = target;
    }
}

static CIImage *blurred(CIImage *image, double radius) {
    return [[image.imageByClampingToExtent imageByApplyingGaussianBlurWithSigma:radius] imageByCroppingToRect:image.extent];
}

static CIImage *framed(CIImage *image, const IZGrade *g, CGSize source, CGSize out, double scale) {
    double w = out.width / scale, h = out.height / scale;
    double x = (source.width - w) / 2 * (1 + g->v[GRADE_ACROSS]);
    double y = (source.height - h) / 2 * (1 + g->v[GRADE_UP]);
    CIImage *placed = image.imageByClampingToExtent;
    if (g->v[GRADE_MIRROR] > 0.5) placed = [placed imageByApplyingTransform:CGAffineTransformMake(-1, 0, 0, 1, source.width, 0)];
    placed = [placed imageByApplyingTransform:CGAffineTransformMake(scale, 0, 0, scale, -x * scale, -y * scale) highQualityDownsample:YES];
    return [placed imageByCroppingToRect:CGRectMake(0, 0, out.width, out.height)];
}

static CIImage *toned(CIImage *image, const IZGrade *g) {
    double tall = image.extent.size.height;
    if (g->v[GRADE_SMOOTH] > 0) {
        CIImage *calm = [image.imageByClampingToExtent imageByApplyingFilter:@"CINoiseReduction"
                                                         withInputParameters:@{@"inputNoiseLevel" : @(0.02 + g->v[GRADE_SMOOTH] * 0.08), @"inputSharpness" : @0.3}];
        calm = [[calm imageByApplyingGaussianBlurWithSigma:tall * 0.0016 * g->v[GRADE_SMOOTH]] imageByCroppingToRect:image.extent];
        image = [image imageByApplyingFilter:@"CIDissolveTransition"
                         withInputParameters:@{@"inputTargetImage" : calm, kCIInputTimeKey : @(g->v[GRADE_SMOOTH] * 0.85)}];
    }
    if (g->v[GRADE_WARMTH] != 0) {
        image = [image imageByApplyingFilter:@"CITemperatureAndTint"
                         withInputParameters:@{
                             @"inputNeutral" : [CIVector vectorWithX:6500 + g->v[GRADE_WARMTH] * 2200 Y:0],
                             @"inputTargetNeutral" : [CIVector vectorWithX:6500 Y:0]
                         }];
    }
    if (g->v[GRADE_BRIGHTNESS] != 0) {
        image = [image imageByApplyingFilter:@"CIExposureAdjust" withInputParameters:@{kCIInputEVKey : @(g->v[GRADE_BRIGHTNESS] * 1.3)}];
    }
    if (g->v[GRADE_CONTRAST] != 0 || g->v[GRADE_COLOR] != 0) {
        image = [image imageByApplyingFilter:@"CIColorControls"
                         withInputParameters:@{
                             kCIInputContrastKey : @(1 + g->v[GRADE_CONTRAST] * 0.4),
                             kCIInputSaturationKey : @(1 + g->v[GRADE_COLOR])
                         }];
    }
    if (g->v[GRADE_VIGNETTE] > 0) {
        CGSize size = image.extent.size;
        image = [image imageByApplyingFilter:@"CIVignetteEffect"
                         withInputParameters:@{
                             kCIInputCenterKey : [CIVector vectorWithX:size.width / 2 Y:size.height / 2],
                             kCIInputRadiusKey : @(hypot(size.width, size.height) * 0.42),
                             kCIInputIntensityKey : @(g->v[GRADE_VIGNETTE]),
                             @"inputFalloff" : @0.5
                         }];
    }
    return image;
}

- (CIImage *)maskFor:(CVPixelBufferRef)frame source:(CGSize)source {
    if (![self.finder performRequests:@[ self.person ] onCVPixelBuffer:frame error:nil]) return nil;
    CVPixelBufferRef found = self.person.results.firstObject.pixelBuffer;
    if (!found) return nil;
    CIImage *mask = [CIImage imageWithCVPixelBuffer:found options:@{kCIImageColorSpace : NSNull.null}];
    return [mask imageByApplyingTransform:CGAffineTransformMakeScale(source.width / mask.extent.size.width, source.height / mask.extent.size.height)];
}

- (CVPixelBufferRef)blankOf:(CGSize)size CF_RETURNS_RETAINED {
    if (!self.pool || !CGSizeEqualToSize(size, self.poolSize)) {
        CVPixelBufferPoolRelease(self.pool);
        self.pool = NULL;
        NSDictionary *shape = @{
            (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
            (id)kCVPixelBufferWidthKey : @(size.width),
            (id)kCVPixelBufferHeightKey : @(size.height),
            (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
            (id)kCVPixelBufferMetalCompatibilityKey : @YES
        };
        CVPixelBufferPoolRef made = NULL;
        CVPixelBufferPoolCreate(NULL, NULL, (__bridge CFDictionaryRef)shape, &made);
        self.pool = made;
        self.poolSize = size;
    }
    CVPixelBufferRef out = NULL;
    if (self.pool) CVPixelBufferPoolCreatePixelBuffer(NULL, self.pool, &out);
    if (out) CVBufferSetAttachment(out, kCVImageBufferCGColorSpaceKey, self.space, kCVAttachmentMode_ShouldPropagate);
    return out;
}

- (CVPixelBufferRef)paint:(CVPixelBufferRef)frame {
    IZGrade grade;
    CGSize target;
    @synchronized(self) {
        grade = _grade;
        target = _target;
    }
    if (target.width < 2 || target.height < 2) return NULL;
    CIImage *image = [CIImage imageWithCVPixelBuffer:frame];
    CGSize source = image.extent.size;
    double aspect = target.width / target.height;
    double w = MIN(source.width, source.height * aspect) / MAX(grade.v[GRADE_ZOOM], 1), h = w / aspect;
    double scale = MIN(1, target.height / h);
    CGSize size = CGSizeMake(MAX(2, floor(w * scale / 2) * 2), MAX(2, floor(h * scale / 2) * 2));
    CIImage *shown = framed(image, &grade, source, size, scale);
    if (grade.v[GRADE_BLUR] > 0) {
        CIImage *mask = [self maskFor:frame source:source];
        if (mask) {
            double closeness = scale * source.height;
            shown = [shown imageByApplyingFilter:@"CIBlendWithRedMask"
                             withInputParameters:@{
                                 kCIInputBackgroundImageKey : blurred(shown, closeness * (0.004 + 0.026 * grade.v[GRADE_BLUR])),
                                 kCIInputMaskImageKey : framed(mask, &grade, source, size, scale)
                             }];
        }
    }
    CVPixelBufferRef out = [self blankOf:size];
    if (!out) return NULL;
    [self.context render:toned(shown, &grade) toCVPixelBuffer:out bounds:CGRectMake(0, 0, size.width, size.height) colorSpace:self.space];
    return out;
}
@end
