// Just enough of esp_http_server for web.c: a request is a struct the
// preview fills in, and the reply is kept for it to write out.
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <sys/types.h>
#include "esp_err.h"
typedef struct {
    const char *uri;
    const char *query;
    const char *auth;
    const char *body;
    size_t content_len;
    size_t body_off;
} httpd_req_t;
typedef enum { HTTP_GET, HTTP_POST } httpd_method_t;
typedef void *httpd_handle_t;
typedef struct {
    const char *uri;
    httpd_method_t method;
    esp_err_t (*handler)(httpd_req_t *r);
} httpd_uri_t;
typedef struct {
    int stack_size, task_priority, core_id, max_open_sockets, max_uri_handlers;
    bool lru_purge_enable;
    int recv_wait_timeout, send_wait_timeout;
} httpd_config_t;
#define HTTPD_DEFAULT_CONFIG() ((httpd_config_t){0})
#define HTTPD_SOCK_ERR_TIMEOUT -3
esp_err_t httpd_start(httpd_handle_t *h, const httpd_config_t *cfg);
esp_err_t httpd_register_uri_handler(httpd_handle_t h, const httpd_uri_t *u);
esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *status);
esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *type);
esp_err_t httpd_resp_set_hdr(httpd_req_t *r, const char *field, const char *value);
esp_err_t httpd_resp_send(httpd_req_t *r, const char *buf, ssize_t len);
size_t httpd_req_get_hdr_value_len(httpd_req_t *r, const char *field);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *field, char *val, size_t size);
esp_err_t httpd_req_get_url_query_str(httpd_req_t *r, char *buf, size_t size);
int httpd_req_to_sockfd(httpd_req_t *r);
int httpd_req_recv(httpd_req_t *r, char *buf, size_t size);
int httpd_send(httpd_req_t *r, const char *buf, size_t size);
