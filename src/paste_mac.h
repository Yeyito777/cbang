#ifndef CBANG_PASTE_MAC_H
#define CBANG_PASTE_MAC_H
#ifdef __OBJC__
NSData *mac_paste(NSPasteboard *pb, const char *mime);
NSString *mac_uti(const char *mime);
#else
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
/* what the clipboard has of a type ("": the list of types), or NULL; not the caller's to release */
CFDataRef mac_paste(id pasteboard, const char *mime);
CFStringRef mac_uti(const char *mime);
#endif
#endif
