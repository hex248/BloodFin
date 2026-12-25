#include "http.h"
#include "os.h"
#include "queue.h"

#include <curl/curl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BODY       (64u * 1024u * 1024u)
#define MAX_PER_HOST   8L
#define CONNECT_MS     10000L
#define MAX_REDIRECTS  5L

typedef struct Request {
    struct Request    *next;
    CURL              *easy;
    struct curl_slist *headers;
    uint8_t           *body;
    size_t             len, cap;
    uint32_t           id;
    bool               writes;
} Request;

static BfMutex         g_mu = BF_MUTEX_INIT;
static Request        *g_pending;
static CURLM          *g_multi;
static BfThread        g_thread;
static uint32_t        g_next_id;
static atomic_bool     g_stopping;
static atomic_llong    g_deadline_ms;
static int             g_writes; // unfinished requests that change something; owned by the worker

static size_t on_body(char *data, size_t size, size_t count, void *user) {
    Request *r = user;
    size_t add = size * count;
    if (add > MAX_BODY - r->len) return 0;
    if (r->len + add > r->cap) {
        size_t cap = r->cap ? r->cap : 16384;
        while (cap < r->len + add) cap *= 2;
        uint8_t *grown = malloc(cap);
        if (!grown) return 0;
        if (r->body) {
            memcpy(grown, r->body, r->len);
            bf_wipe(r->body, r->len);
            free(r->body);
        }
        r->body = grown;
        r->cap = cap;
    }
    memcpy(r->body + r->len, data, add);
    r->len += add;
    return add;
}

static void free_request(Request *r) {
    if (r->easy) curl_easy_cleanup(r->easy);
    curl_slist_free_all(r->headers);
    // an answer can hold an access token.
    if (r->body) bf_wipe(r->body, r->len);
    free(r->body);
    free(r);
}

static void finish(Request *r, CURLcode code) {
    if (r->writes) g_writes--;
    long status = 0;
    const char *url = NULL;
    curl_easy_getinfo(r->easy, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(r->easy, CURLINFO_EFFECTIVE_URL, &url);
    size_t head = url ? strlen(url) : 0;
    size_t body = code == CURLE_OK ? r->len : 0;
    uint8_t *data = malloc(head + body + 1);
    if (data) {
        if (head) memcpy(data, url, head);
        if (body) memcpy(data + head, r->body, body);
        bf_queue_push(BF_EVENT_HTTP, r->id, code == CURLE_OK ? status : -(int64_t)code, data, head, body);
    } else {
        bf_queue_push(BF_EVENT_HTTP, r->id, -(int64_t)CURLE_OUT_OF_MEMORY, NULL, 0, 0);
    }
    free_request(r);
}

static void add_pending(void) {
    bf_lock(&g_mu);
    Request *list = g_pending;
    g_pending = NULL;
    bf_unlock(&g_mu);
    // the list is newest first.
    Request *ordered = NULL;
    while (list) {
        Request *next = list->next;
        list->next = ordered;
        ordered = list;
        list = next;
    }
    while (ordered) {
        Request *next = ordered->next;
        ordered->next = NULL;
        if (ordered->writes) g_writes++;
        if (curl_multi_add_handle(g_multi, ordered->easy) != CURLM_OK) finish(ordered, CURLE_FAILED_INIT);
        ordered = next;
    }
}

static BF_THREAD worker(void *arg) {
    (void)arg;
    for (;;) {
        // read first, so a request queued just before stopping is still picked up.
        bool stopping = atomic_load(&g_stopping);
        add_pending();
        int running = 0;
        curl_multi_perform(g_multi, &running);
        CURLMsg *msg;
        int left;
        while ((msg = curl_multi_info_read(g_multi, &left))) {
            if (msg->msg != CURLMSG_DONE) continue;
            Request *r = NULL;
            CURLcode code = msg->data.result;
            curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &r);
            curl_multi_remove_handle(g_multi, msg->easy_handle);
            finish(r, code);
        }
        int wait = 60000;
        if (stopping) {
            long long rest = atomic_load(&g_deadline_ms) - bf_now_ms();
            // nobody is left to read an answer, but reports still have to arrive.
            if (!g_writes || rest <= 0) return BF_THREAD_END;
            wait = (int)rest;
        }
        curl_multi_poll(g_multi, NULL, 0, wait, NULL);
    }
}

static bool start_worker(void) {
    if (g_multi) return true;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return false;
    g_multi = curl_multi_init();
    if (!g_multi) return false;
    curl_multi_setopt(g_multi, CURLMOPT_MAX_HOST_CONNECTIONS, MAX_PER_HOST);
    if (!bf_thread_start(&g_thread, worker, NULL)) {
        curl_multi_cleanup(g_multi);
        g_multi = NULL;
        return false;
    }
    return true;
}

static bool add_headers(Request *r, const uint8_t *headers, size_t len) {
    size_t at = 0;
    while (at < len) {
        const uint8_t *end = memchr(headers + at, '\n', len - at);
        size_t n = end ? (size_t)(end - (headers + at)) : len - at;
        char *line = bf_dup(headers + at, n);
        struct curl_slist *grown = line ? curl_slist_append(r->headers, line) : NULL;
        free(line);
        if (!grown) return false;
        r->headers = grown;
        at += n + 1;
    }
    return true;
}

static bool allow_protocols(CURL *easy, bool secure) {
#if LIBCURL_VERSION_NUM >= 0x075500
    return curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https") == CURLE_OK
        && curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, secure ? "https" : "http,https") == CURLE_OK;
#else
    const long web = CURLPROTO_HTTP | CURLPROTO_HTTPS;
    return curl_easy_setopt(easy, CURLOPT_PROTOCOLS, web) == CURLE_OK
        && curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS, secure ? (long)CURLPROTO_HTTPS : web) == CURLE_OK;
#endif
}

uint32_t bf_http_start(const uint8_t *method, size_t method_len, const uint8_t *url, size_t url_len,
                       const uint8_t *headers, size_t headers_len, const uint8_t *body, size_t body_len,
                       uint32_t timeout_ms) {
    if (atomic_load(&g_stopping) || !start_worker()) return 0;
    Request *r = calloc(1, sizeof(*r));
    char *method_text = bf_dup(method, method_len);
    char *url_text = bf_dup(url, url_len);
    if (r) r->easy = curl_easy_init();
    if (!r || !method_text || !url_text || !r->easy || !add_headers(r, headers, headers_len)) goto fail;

    CURL *easy = r->easy;
    bool ok = curl_easy_setopt(easy, CURLOPT_URL, url_text) == CURLE_OK
        // redirects may upgrade to https, but never step down from it or leave the web.
        && allow_protocols(easy, strncasecmp(url_text, "https:", 6) == 0);
    if (!ok) goto fail;
    // a redirect must not carry a password or report to some other server.
    r->writes = strcmp(method_text, "GET") != 0;
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, r->writes ? 0L : 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, MAX_REDIRECTS);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, CONNECT_MS);
    curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, (long)timeout_ms);
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    if (bf_ca_file()) curl_easy_setopt(easy, CURLOPT_CAINFO, bf_ca_file());
    curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(easy, CURLOPT_USERAGENT, "BloodFin");
    curl_easy_setopt(easy, CURLOPT_HTTPHEADER, r->headers);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, r);
    curl_easy_setopt(easy, CURLOPT_PRIVATE, r);
    if (r->writes) {
        curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body_len);
        if (curl_easy_setopt(easy, CURLOPT_COPYPOSTFIELDS, body_len ? (const char *)body : "") != CURLE_OK) goto fail;
        curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, method_text);
    }
    free(method_text);
    free(url_text);

    bf_lock(&g_mu);
    if (++g_next_id == 0) g_next_id = 1;
    uint32_t id = r->id = g_next_id;
    r->next = g_pending;
    g_pending = r;
    bf_unlock(&g_mu);
    curl_multi_wakeup(g_multi);
    return id;
fail:
    if (r) free_request(r);
    free(method_text);
    free(url_text);
    return 0;
}

void bf_http_stop(uint32_t wait_ms) {
    if (!g_multi) return;
    atomic_store(&g_deadline_ms, bf_now_ms() + wait_ms);
    atomic_store(&g_stopping, true);
    curl_multi_wakeup(g_multi);
    // the process is about to exit, so requests past the deadline are left to it.
    bf_thread_join(g_thread);
}
