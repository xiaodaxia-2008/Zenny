#include "../subtitle_rasterizer.h"

#include <algorithm>
#include <cstdint>
#include <string>

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

namespace zenny::core
{
namespace
{
CFStringRef makeString(const std::string &text)
{
    return CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(text.data()),
        static_cast<CFIndex>(text.size()), kCFStringEncodingUTF8, false);
}
} // namespace

bool drawSubtitleOverlay(std::uint8_t *rgba, int width, int height,
                         const std::string &text)
{
    if (!rgba || width <= 0 || height <= 0 || text.empty()) {
        return false;
    }
    CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(
        rgba, static_cast<std::size_t>(width), static_cast<std::size_t>(height),
        8, static_cast<std::size_t>(width) * 4, colorSpace,
        kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(colorSpace);
    if (!context) {
        return false;
    }
    CFStringRef string = makeString(text);
    if (!string) {
        CGContextRelease(context);
        return false;
    }
    const CGFloat fontSize = std::clamp(height / 22, 18, 64);
    CTFontRef font =
        CTFontCreateWithName(CFSTR("PingFang SC"), fontSize, nullptr);
    const void *keys[] = {kCTFontAttributeName};
    const void *values[] = {font};
    CFDictionaryRef attributes = CFDictionaryCreate(
        kCFAllocatorDefault, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef attributed =
        CFAttributedStringCreate(kCFAllocatorDefault, string, attributes);
    CTFramesetterRef framesetter =
        CTFramesetterCreateWithAttributedString(attributed);
    CGMutablePathRef path = CGPathCreateMutable();
    const CGFloat margin = width * 0.05;
    CGPathAddRect(
        path, nullptr,
        CGRectMake(margin, height * 0.70, width - margin * 2.0, height * 0.24));
    CTFrameRef frame =
        CTFramesetterCreateFrame(framesetter, CFRangeMake(0, 0), path, nullptr);
    const double outline = std::max(1.0, fontSize / 16.0);

    CGContextSetTextMatrix(context, CGAffineTransformIdentity);
    CGContextSetLineWidth(context, outline * 2.0);
    CGContextSetRGBStrokeColor(context, 0.0, 0.0, 0.0, 1.0);
    CGContextSetTextDrawingMode(context, kCGTextStroke);
    CTFrameDraw(frame, context);
    CGContextSetTextDrawingMode(context, kCGTextFill);
    CGContextSetRGBFillColor(context, 1.0, 1.0, 1.0, 1.0);
    CTFrameDraw(frame, context);

    CFRelease(frame);
    CFRelease(path);
    CFRelease(framesetter);
    CFRelease(attributed);
    CFRelease(attributes);
    if (font) {
        CFRelease(font);
    }
    CFRelease(string);
    CGContextRelease(context);
    return true;
}
} // namespace zenny::core
