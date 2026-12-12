/*
 * GET /api/mqtt for the companion page's MQTT card (P33; companion.md 4 row 16, CompanionServer.settings):
 *  - "Allow settings from the browser" off -> 403 {"error":"disabled"} first, like every settings route;
 *  - GET -> MqttBridge.info (mqtt_info_json: status, connected, enabled, broker, tls, device_id, name_taken?,
 *    device_name, state_topic, command_topic, discovery_prefix, last_publish_s?, connected_s?, counts{});
 *  - any other method falls through to Android's action branch (the documented quirk): POST /api/mqtt with
 *    {"key":...} runs SettingsApi.action like POST /api/settings/action, with the same origin, length and JSON checks
 *    (sapi_handle answers for a path other than /api/settings with the action branch).
 * It also hands the bridge's status to settings_api.c (pref_mqtt_status in the tree and in /api/settings/action).
 */
#include "httpd.h"
#include "jw.h"
#include "reg.h"

#include <string.h>

/* mqtt.c */
int mqtt_info_json(JsonW *w);
const char *mqtt_status_text(char *buf, size_t n);
/* settings_api.c (P14) */
int sapi_allowed(void);
int sapi_handle(const HttpReq *r, JsonW *out);
extern const char *(*sapi_mqtt_status)(char *buf, size_t n);

REGISTER_HTTP("*", "/api/mqtt", api_mqtt, 0);
int api_mqtt(const struct HttpReq *req_, struct HttpResp *resp_)
{
    if (!sapi_allowed()) {
        http_err(resp_, 403, "disabled");
        return HTTP_DONE;
    }
    JsonW w;
    jw_init(&w, 0);
    if (!strcmp(req_->method, "GET")) {
        if (mqtt_info_json(&w) != 0) {
            jw_free(&w);
            http_err(resp_, 503, "timeout");
            return HTTP_DONE;
        }
        http_json(resp_, 200, &w);
        return HTTP_DONE;
    }
    int status = sapi_handle(req_, &w);
    http_json(resp_, status, &w);
    return HTTP_DONE;
}

/* before the first settings request can come (the companion starts at INIT_SERVICES + 50) */
REGISTER_INIT(api_mqtt_init, INIT_SERVICES + 1);
int api_mqtt_init(void)
{
    sapi_mqtt_status = mqtt_status_text;
    return 0;
}
