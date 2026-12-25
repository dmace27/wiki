#ifndef KC_SERVICE_KC_SERVICE_H
#define KC_SERVICE_KC_SERVICE_H

/* The only two functions libkc_service exports. See apps/mac/ENGINE.md. */

#ifdef __cplusplus
extern "C" {
#endif

/* Answer one JSON request with a JSON response. Never throws and never returns
 * null. Give the result back to kc_service_free. */
char* kc_service_call(const char* request_json);

/* Free a response. Null is allowed. */
void kc_service_free(char* response);

#ifdef __cplusplus
}
#endif

#endif
