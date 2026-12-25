// the desktop session: saved access tokens, media controls and lan server discovery.
#pragma once
#include <stddef.h>
#include <stdint.h>

// access tokens in the secret service, one per server and user. a lookup answers BF_EVENT_SECRET
// with status 1 and the token, 0 when there is none, or -1 when the keyring is unavailable. a store
// answers 1 or -1.
void bf_secret_lookup(uint32_t id, const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len);
void bf_secret_store(uint32_t id, const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len,
                     const uint8_t *token, size_t token_len);
void bf_secret_clear(const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len);

// mpris. commands arrive as BF_EVENT_MEDIA, with the action as id and its argument as status.
enum {
    BF_MEDIA_PLAY_PAUSE = 1, BF_MEDIA_PLAY, BF_MEDIA_PAUSE, BF_MEDIA_STOP, BF_MEDIA_NEXT, BF_MEDIA_PREVIOUS,
    BF_MEDIA_SEEK_BY_MS, BF_MEDIA_SEEK_TO_MS, BF_MEDIA_VOLUME,
};
enum { BF_MEDIA_CAN_NEXT = 1, BF_MEDIA_CAN_PREVIOUS = 2 };
void bf_media_show(const uint8_t *title, size_t title_len, const uint8_t *subtitle, size_t subtitle_len,
                   const uint8_t *art_url, size_t art_len, uint64_t duration_ms, uint32_t flags);
void bf_media_progress(uint32_t playing, uint64_t position_ms, uint32_t volume, uint32_t seeked);
void bf_media_hide(void);

// asks the lan for jellyfin servers. each reply is a BF_EVENT_SERVER with status 1 and the server's
// json, and status 0 ends the search.
void bf_discover(void);

// waits briefly for keyring writes still under way.
void bf_desktop_stop(void);
