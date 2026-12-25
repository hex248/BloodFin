#include "desktop.h"
#include "os.h"
#include "queue.h"

#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <MediaPlayer/MediaPlayer.h>
#import <Security/Security.h>
#include <stdlib.h>
#include <string.h>

#define SERVICE @"dev.bloodfin.BloodFin"

// keychain. it can stop to ask the user something, so it stays off the ui thread, in order.

static dispatch_queue_t secrets(void) {
    static dispatch_queue_t queue;
    static dispatch_once_t  once;
    dispatch_once(&once, ^{ queue = dispatch_queue_create("dev.bloodfin.secrets", DISPATCH_QUEUE_SERIAL); });
    return queue;
}

static NSString *text_of(const uint8_t *text, size_t len) {
    NSString *s = [[NSString alloc] initWithBytes:text length:len encoding:NSUTF8StringEncoding];
    return s ? s : @"";
}

static NSMutableDictionary *entry_for(const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len) {
    NSString *account = [NSString stringWithFormat:@"%@/%@", text_of(server, server_len), text_of(user, user_len)];
    return [@{ (id)kSecClass: (id)kSecClassGenericPassword, (id)kSecAttrService: SERVICE, (id)kSecAttrAccount: account } mutableCopy];
}

static void report(const char *what, OSStatus status) {
    NSString *why = CFBridgingRelease(SecCopyErrorMessageString(status, NULL));
    fprintf(stderr, "bloodfin keychain %s: %s\n", what, why.UTF8String);
}

void bf_secret_lookup(uint32_t id_, const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len) {
    NSMutableDictionary *query = entry_for(server, server_len, user, user_len);
    query[(id)kSecReturnData] = @YES;
    dispatch_async(secrets(), ^{
        CFTypeRef found = NULL;
        OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &found);
        NSData *token = CFBridgingRelease(found);
        if (status != errSecSuccess && status != errSecItemNotFound) report("lookup", status);
        int64_t result = status == errSecSuccess ? 1 : status == errSecItemNotFound ? 0 : -1;
        bf_queue_push_copy(BF_EVENT_SECRET, id_, result, token.bytes, result == 1 ? token.length : 0);
    });
}

void bf_secret_store(uint32_t id_, const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len,
                     const uint8_t *token, size_t token_len) {
    NSMutableDictionary *entry = entry_for(server, server_len, user, user_len);
    NSData *data = [NSData dataWithBytes:token length:token_len];
    dispatch_async(secrets(), ^{
        // replacing, not updating: an entry an older build made may not let this one change it.
        SecItemDelete((__bridge CFDictionaryRef)entry);
        entry[(id)kSecValueData] = data;
        entry[(id)kSecAttrLabel] = @"BloodFin sign-in";
        OSStatus status = SecItemAdd((__bridge CFDictionaryRef)entry, NULL);
        if (status != errSecSuccess) report("store", status);
        bf_queue_push_copy(BF_EVENT_SECRET, id_, status == errSecSuccess ? 1 : -1, NULL, 0);
    });
}

void bf_secret_clear(const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len) {
    NSMutableDictionary *entry = entry_for(server, server_len, user, user_len);
    dispatch_async(secrets(), ^{ SecItemDelete((__bridge CFDictionaryRef)entry); });
}

void bf_desktop_stop(void) {
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_async(secrets(), ^{ dispatch_semaphore_signal(done); });
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
}

// media keys and the now playing panel. all of it runs on the ui thread.

static NSMutableDictionary *g_playing;
static NSString            *g_art_url;

static void send_media(uint32_t action, int64_t value) { bf_queue_push_copy(BF_EVENT_MEDIA, action, value, NULL, 0); }

static void on_command(MPRemoteCommand *command, uint32_t action) {
    [command addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *event) {
        (void)event;
        send_media(action, 0);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
}

static void listen_once(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        MPRemoteCommandCenter *center = MPRemoteCommandCenter.sharedCommandCenter;
        on_command(center.togglePlayPauseCommand, BF_MEDIA_PLAY_PAUSE);
        on_command(center.playCommand, BF_MEDIA_PLAY);
        on_command(center.pauseCommand, BF_MEDIA_PAUSE);
        on_command(center.stopCommand, BF_MEDIA_STOP);
        on_command(center.nextTrackCommand, BF_MEDIA_NEXT);
        on_command(center.previousTrackCommand, BF_MEDIA_PREVIOUS);
        [center.changePlaybackPositionCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *event) {
            send_media(BF_MEDIA_SEEK_TO_MS, (int64_t)(((MPChangePlaybackPositionCommandEvent *)event).positionTime * 1000));
            return MPRemoteCommandHandlerStatusSuccess;
        }];
    });
}

static void fetch_art(NSString *url) {
    if ([url isEqualToString:g_art_url]) return;
    g_art_url = url;
    NSURL *address = url.length ? [NSURL URLWithString:url] : nil;
    if (!address) return;
    [[NSURLSession.sharedSession dataTaskWithURL:address completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        (void)response; (void)error;
        NSImage *image = data ? [[NSImage alloc] initWithData:data] : nil;
        if (!image) return;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!g_playing || ![url isEqualToString:g_art_url]) return;
            g_playing[MPMediaItemPropertyArtwork] = [[MPMediaItemArtwork alloc] initWithBoundsSize:image.size requestHandler:^NSImage *(CGSize size) {
                (void)size;
                return image;
            }];
            MPNowPlayingInfoCenter.defaultCenter.nowPlayingInfo = g_playing;
        });
    }] resume];
}

void bf_media_show(const uint8_t *title, size_t title_len, const uint8_t *subtitle, size_t subtitle_len,
                   const uint8_t *art_url, size_t art_len, uint64_t duration_ms, uint32_t flags) {
    @autoreleasepool {
        listen_once();
        MPRemoteCommandCenter *center = MPRemoteCommandCenter.sharedCommandCenter;
        center.nextTrackCommand.enabled = (flags & BF_MEDIA_CAN_NEXT) != 0;
        center.previousTrackCommand.enabled = (flags & BF_MEDIA_CAN_PREVIOUS) != 0;
        NSString *art = text_of(art_url, art_len);
        MPMediaItemArtwork *old = [art isEqualToString:g_art_url] ? g_playing[MPMediaItemPropertyArtwork] : nil;
        g_playing = [@{
            MPMediaItemPropertyTitle: text_of(title, title_len),
            MPMediaItemPropertyArtist: text_of(subtitle, subtitle_len),
            MPMediaItemPropertyPlaybackDuration: @(duration_ms / 1000.0),
            MPNowPlayingInfoPropertyMediaType: @(MPNowPlayingInfoMediaTypeVideo),
        } mutableCopy];
        if (old) g_playing[MPMediaItemPropertyArtwork] = old;
        fetch_art(art);
        MPNowPlayingInfoCenter.defaultCenter.nowPlayingInfo = g_playing;
    }
}

void bf_media_progress(uint32_t playing, uint64_t position_ms, uint32_t volume, uint32_t seeked) {
    (void)volume; (void)seeked;
    if (!g_playing) return;
    @autoreleasepool {
        g_playing[MPNowPlayingInfoPropertyElapsedPlaybackTime] = @(position_ms / 1000.0);
        g_playing[MPNowPlayingInfoPropertyPlaybackRate] = @(playing ? 1.0 : 0.0);
        MPNowPlayingInfoCenter *center = MPNowPlayingInfoCenter.defaultCenter;
        center.nowPlayingInfo = g_playing;
        center.playbackState = playing ? MPNowPlayingPlaybackStatePlaying : MPNowPlayingPlaybackStatePaused;
    }
}

void bf_media_hide(void) {
    g_playing = nil;
    g_art_url = nil;
    MPNowPlayingInfoCenter *center = MPNowPlayingInfoCenter.defaultCenter;
    center.nowPlayingInfo = nil;
    center.playbackState = MPNowPlayingPlaybackStateStopped;
}

// keeping the screen on

void bf_desktop_keep_awake(bool awake) {
    static IOPMAssertionID held;
    if (awake == (held != 0)) return;
    if (awake) {
        if (IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleDisplaySleep, kIOPMAssertionLevelOn, CFSTR("Playing video"), &held) != kIOReturnSuccess) held = 0;
    } else {
        IOPMAssertionRelease(held);
        held = 0;
    }
}

// the toolkit lets our drawing run under a see-through title bar.
uint32_t bf_window_frame(uint64_t host) { (void)host; return BF_FRAME_OVERLAID; }
void     bf_window_action(uint64_t host, uint32_t action) { (void)host; (void)action; }

// places

size_t bf_place(uint32_t which, uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSString *path;
        if (which == BF_PLACE_ASSETS) {
            // outside an app bundle this is the folder the program is in.
            path = [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@"assets"];
        } else {
            NSString *support = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
            path = [support stringByAppendingPathComponent:@"BloodFin"];
        }
        return path ? bf_copy_out(path.UTF8String, out, cap) : 0;
    }
}
