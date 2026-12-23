/* paste_mac.m: what is on the macOS clipboard, as the types and bytes programs ask for (desk.c).
 *
 * The clipboard there says what it holds in the system's own terms. Pictures often come as TIFF alone, and
 * are given as PNG. A picture file copied in Finder is a file name with the file's icon beside it; here it is
 * the picture itself: as it is while it is small enough to pass on, or else turned upright, made smaller and
 * packed as JPEG, or PNG if it has transparent parts. Its icon is never given for it. */
#import <AppKit/AppKit.h>
#import <ImageIO/ImageIO.h>
#include "paste_mac.h"
#include <stdlib.h>
#include <string.h>

#define PASS_BYTES (3u << 20)
#define PASS_SIDE 8000
#define MAX_SIDE 2576
#define MIN_SIDE 256

static const struct { const char *mime; NSString *uti; } known[] = {
    { "image/png", @"public.png" }, { "image/jpeg", @"public.jpeg" }, { "image/gif", @"com.compuserve.gif" },
    { "image/webp", @"org.webmproject.webp" }, { "image/webp", @"public.webp" }, { "image/tiff", @"public.tiff" },
    { "text/plain", @"public.utf8-plain-text" }, { "text/plain;charset=utf-8", @"public.utf8-plain-text" }, { "text/html", @"public.html" },
    { "text/uri-list", @"public.file-url" },
};
enum { KNOWN = sizeof known / sizeof *known, PICTURES = 5 };

static NSString *uti_of(const char *mime) {
    for (int i = 0; i < KNOWN; i++) if (!strcmp(mime, known[i].mime)) return known[i].uti;
    return [NSString stringWithUTF8String:mime];
}

NSString *mac_uti(const char *mime) { return uti_of(mime); }

/* The one picture file on the clipboard: its URL, what it is given as, and whether that is the file as it is.
 * A list of files with a picture in it that is not just one file has a mime and no URL: it cannot be read,
 * and must not be answered with an icon. */
typedef struct { NSURL *url; const char *mime; BOOL as_it_is; } PictureFile;

static const char *pass_mime(CFStringRef uti) {
    for (int i = 0; uti && i < PICTURES; i++) if ([known[i].uti isEqualToString:(NSString *)uti]) return known[i].mime;
    return NULL;
}

static long number(NSDictionary *d, CFStringRef key) {
    id v = d[(NSString *)key];
    return [v isKindOfClass:NSNumber.class] ? [v longValue] : 0;
}

static PictureFile look_at(NSURL *url) {
    PictureFile none = { nil, NULL, NO }, f = { url.filePathURL, "image/png", NO };
    if (!f.url) return none;
    CGImageSourceRef src = CGImageSourceCreateWithURL((CFURLRef)f.url, NULL);
    if (!src || CGImageSourceGetCount(src) < 1) {
        if (src) CFRelease(src);
        NSArray *names = @[ @"png", @"jpg", @"jpeg", @"jpe", @"gif", @"webp", @"heic", @"heif", @"hif", @"avif", @"tif", @"tiff", @"bmp", @"jp2", @"dng" ];
        return [names containsObject:f.url.pathExtension.lowercaseString] ? f : none;     /* called a picture, and cannot be read */
    }
    const char *mime = pass_mime(CGImageSourceGetType(src));
    NSDictionary *p = [(NSDictionary *)CGImageSourceCopyPropertiesAtIndex(src, CGImageSourceGetPrimaryImageIndex(src), NULL) autorelease];
    CFRelease(src);
    long w = number(p, kCGImagePropertyPixelWidth), h = number(p, kCGImagePropertyPixelHeight), turned = number(p, kCGImagePropertyOrientation);
    NSNumber *size = nil;
    [f.url getResourceValue:&size forKey:NSURLFileSizeKey error:NULL];
    f.as_it_is = mime && size && size.unsignedLongLongValue <= PASS_BYTES && w > 0 && h > 0 && w <= PASS_SIDE && h <= PASS_SIDE && turned <= 1;
    f.mime = f.as_it_is ? mime : number(p, kCGImagePropertyHasAlpha) ? "image/png" : "image/jpeg";
    return f;
}

static PictureFile picture_file(NSPasteboard *pb) {
    PictureFile none = { nil, NULL, NO };
    NSArray<NSURL *> *urls = [pb readObjectsForClasses:@[ NSURL.class ] options:@{ NSPasteboardURLReadingFileURLsOnlyKey: @YES }];
    if (urls.count == 1) return look_at(urls.firstObject);
    for (NSURL *u in urls)
        if (look_at(u).mime) return (PictureFile){ nil, "image/png", NO };
    return none;
}

static NSData *pack(CGImageSourceRef src, const char *mime, long side) {
    NSDictionary *how = @{ (NSString *)kCGImageSourceCreateThumbnailFromImageAlways: @YES, (NSString *)kCGImageSourceCreateThumbnailWithTransform: @YES,
                           (NSString *)kCGImageSourceThumbnailMaxPixelSize: @(side), (NSString *)kCGImageSourceShouldCacheImmediately: @YES };
    CGImageRef img = CGImageSourceCreateThumbnailAtIndex(src, CGImageSourceGetPrimaryImageIndex(src), (CFDictionaryRef)how);
    if (!img) return nil;
    NSMutableData *out = [NSMutableData data];
    CGImageDestinationRef to = CGImageDestinationCreateWithData((CFMutableDataRef)out, (CFStringRef)uti_of(mime), 1, NULL);
    BOOL ok = NO;
    if (to) {
        CGImageDestinationAddImage(to, img, (CFDictionaryRef)@{ (NSString *)kCGImageDestinationLossyCompressionQuality: @0.85 });
        ok = CGImageDestinationFinalize(to);
        CFRelease(to);
    }
    CGImageRelease(img);
    return ok ? out : nil;
}

static NSData *file_bytes(PictureFile f) {
    if (!f.url) return nil;
    if (f.as_it_is) {
        NSData *d = [NSData dataWithContentsOfURL:f.url];
        CGImageSourceRef src = d && d.length <= PASS_BYTES ? CGImageSourceCreateWithData((CFDataRef)d, NULL) : NULL;
        if (!src) return nil;
        const char *mime = pass_mime(CGImageSourceGetType(src));         /* the file may be another one by now */
        BOOL same = mime && !strcmp(mime, f.mime) && CGImageSourceGetCount(src);
        CFRelease(src);
        return same ? d : nil;
    }
    CGImageSourceRef src = CGImageSourceCreateWithURL((CFURLRef)f.url, NULL);
    if (!src) return nil;
    NSData *d = nil;
    for (long side = MAX_SIDE; !d && side >= MIN_SIDE; side = side * 3 / 4) {
        NSData *t = pack(src, f.mime, side);
        if (!t) break;
        if (t.length <= PASS_BYTES) d = t;
    }
    CFRelease(src);
    return d;
}

static NSData *tiff_as_png(NSData *tiff) {
    NSBitmapImageRep *r = tiff ? [NSBitmapImageRep imageRepWithData:tiff] : nil;
    return [r representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

NSData *mac_paste(NSPasteboard *pb, const char *mime) {
    PictureFile f = picture_file(pb);
    int picture = !strncmp(mime, "image/", 6);
    if (!*mime) {
        NSMutableArray *have = [NSMutableArray array];
        if (f.mime) [have addObject:@(f.mime)];
        for (int i = 0; i < KNOWN; i++) {
            NSString *name = @(known[i].mime);
            if ([have containsObject:name] || strchr(known[i].mime, ';') || (f.mime && !strncmp(known[i].mime, "image/", 6))) continue;
            NSArray *any = !strcmp(known[i].mime, "image/png") ? @[ known[i].uti, @"public.tiff" ] : @[ known[i].uti ];
            if ([pb availableTypeFromArray:any]) [have addObject:name];
        }
        return [[have componentsJoinedByString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
    }
    if (f.mime && picture) return strcmp(mime, f.mime) ? nil : file_bytes(f);
    if (!strncmp(mime, "text/plain", 10)) return [[pb stringForType:NSPasteboardTypeString] dataUsingEncoding:NSUTF8StringEncoding];
    if (!strcmp(mime, "image/webp")) {
        NSString *t = [pb availableTypeFromArray:@[ known[3].uti, known[4].uti ]];
        return t ? [pb dataForType:t] : nil;
    }
    NSData *d = [pb dataForType:uti_of(mime)];
    return d || strcmp(mime, "image/png") ? d : tiff_as_png([pb dataForType:@"public.tiff"]);
}
