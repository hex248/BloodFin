// http and https through libcurl, on one worker thread.
#pragma once
#include <stddef.h>
#include <stdint.h>

// starts a request and answers its id, 0 when it could not start. `headers` holds one header per
// line. the result arrives as BF_EVENT_HTTP: status is the http status, or a negated curl error;
// the context is the final url and the payload is the body.
uint32_t bf_http_start(const uint8_t *method, size_t method_len, const uint8_t *url, size_t url_len,
                       const uint8_t *headers, size_t headers_len, const uint8_t *body, size_t body_len,
                       uint32_t timeout_ms);
// finishes what is under way for up to `wait_ms`, then stops the worker.
void     bf_http_stop(uint32_t wait_ms);
