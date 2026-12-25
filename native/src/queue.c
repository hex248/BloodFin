#include "queue.h"
#include "os.h"

#include <stdlib.h>
#include <string.h>

typedef struct Event {
    struct Event *next;
    uint8_t      *data;
    size_t        head, body;
    int64_t       status;
    uint32_t      kind, id;
} Event;

static BfMutex g_mu = BF_MUTEX_INIT;
static Event  *g_first, *g_last;
static Event  *g_current; // ui thread only

int32_t bf_queue_fd(void) { return bf_signal_fd(BF_SIGNAL_QUEUE); }

void bf_queue_wake(void) { bf_signal_raise(BF_SIGNAL_QUEUE); }

void bf_queue_push(uint32_t kind, uint32_t id, int64_t status, uint8_t *data, size_t head, size_t body) {
    Event *event = malloc(sizeof(*event));
    if (!event) {
        free(data);
        return;
    }
    *event = (Event){ .data = data, .head = head, .body = body, .status = status, .kind = kind, .id = id };
    bf_lock(&g_mu);
    if (g_last) g_last->next = event;
    else g_first = event;
    g_last = event;
    bf_unlock(&g_mu);
    bf_queue_wake();
}

void bf_queue_push_copy(uint32_t kind, uint32_t id, int64_t status, const void *data, size_t len) {
    uint8_t *copy = len ? malloc(len) : NULL;
    if (len && !copy) return;
    if (len) memcpy(copy, data, len);
    bf_queue_push(kind, id, status, copy, 0, len);
}

static void drop_current(void) {
    if (!g_current) return;
    // payloads can hold access tokens.
    if (g_current->data) bf_wipe(g_current->data, g_current->head + g_current->body);
    free(g_current->data);
    free(g_current);
    g_current = NULL;
}

uint32_t bf_queue_next(int64_t *out, size_t len) {
    drop_current();
    if (len < BF_EVENT_FIELDS) return 0;
    bf_lock(&g_mu);
    if (!g_first) bf_signal_clear(BF_SIGNAL_QUEUE);
    else {
        g_current = g_first;
        g_first = g_first->next;
        if (!g_first) g_last = NULL;
    }
    bf_unlock(&g_mu);
    if (!g_current) return 0;
    out[BF_EVENT_KIND] = g_current->kind;
    out[BF_EVENT_ID] = g_current->id;
    out[BF_EVENT_STATUS] = g_current->status;
    out[BF_EVENT_HEAD] = (int64_t)g_current->head;
    out[BF_EVENT_BODY] = (int64_t)g_current->body;
    return 1;
}

void bf_queue_read(uint8_t *head, size_t head_cap, uint8_t *body, size_t body_cap) {
    if (!g_current) return;
    size_t head_len = g_current->head < head_cap ? g_current->head : head_cap;
    size_t body_len = g_current->body < body_cap ? g_current->body : body_cap;
    if (head_len) memcpy(head, g_current->data, head_len);
    if (body_len) memcpy(body, g_current->data + g_current->head, body_len);
}

char *bf_dup(const uint8_t *text, size_t len) {
    if (len && memchr(text, 0, len)) return NULL;
    char *out = malloc(len + 1);
    if (!out) return NULL;
    if (len) memcpy(out, text, len);
    out[len] = 0;
    return out;
}

size_t bf_copy_out(const char *text, uint8_t *out, size_t cap) {
    size_t len = strlen(text);
    if (len > cap) return 0;
    memcpy(out, text, len);
    return len;
}
