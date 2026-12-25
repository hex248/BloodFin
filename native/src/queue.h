// results from the native worker threads, read by the ui thread.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { BF_EVENT_HTTP = 1, BF_EVENT_SECRET, BF_EVENT_SERVER, BF_EVENT_MEDIA };

// indices into the array bf_queue_next fills.
enum { BF_EVENT_KIND, BF_EVENT_ID, BF_EVENT_STATUS, BF_EVENT_HEAD, BF_EVENT_BODY, BF_EVENT_FIELDS };

// takes ownership of `data`, which holds `head` bytes of context followed by `body` bytes of payload.
void bf_queue_push(uint32_t kind, uint32_t id, int64_t status, uint8_t *data, size_t head, size_t body);
void bf_queue_push_copy(uint32_t kind, uint32_t id, int64_t status, const void *data, size_t len);

int32_t  bf_queue_fd(void);
// makes the oldest event current and describes it. answers 0 when there is none.
uint32_t bf_queue_next(int64_t *out, size_t len);
// copies the current event's bytes: its context, then its payload.
void     bf_queue_read(uint8_t *head, size_t head_cap, uint8_t *body, size_t body_cap);
// makes bf_queue_fd readable without adding an event.
void     bf_queue_wake(void);

char *bf_dup(const uint8_t *text, size_t len);
// answers the text's length, 0 when it does not fit.
size_t bf_copy_out(const char *text, uint8_t *out, size_t cap);
