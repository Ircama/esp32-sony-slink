/* WiFi station + mDNS + service supervisor. Driven only by the persistent settings. */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_pm.h"
#include "soc/soc_caps.h"
#if SOC_WIFI_HE_SUPPORT
#include "esp_wifi_he.h"
#endif
#include "mdns.h"
#include "esp_mac.h"
#include "lwip/sockets.h"
#include "net.h"
#include "matter.h"
#include "svcmem.h"
#include "settings.h"
#include "rs232.h"
#include "state.h"
#include "cli.h"
#include "mem.h"

#define NB_APPLY  1u
#define NB_STATE  2u
#define NB_WS     4u
#define NB_NET    8u

static SemaphoreHandle_t s_mtx;
static TaskHandle_t s_task;
static esp_netif_t *s_netif;
static esp_timer_handle_t s_rc_timer;
static bool s_wifi_inited, s_wifi_started, s_have_ip, s_mdns_inited, s_mdns_web, s_mdns_app, s_mdns_tls;
static char s_ap_ssid[33], s_ap_pass[65];       /* credentials currently applied to the driver */
static char s_mqtt_applied[96 + 32 + 64 + 3];   /* uri/user/pass the MQTT bridge was started with */
static esp_ip4_addr_t s_ip;
static char s_dns_name[64];                     /* name the router's DNS gives to our IP (reverse lookup), e.g. slink.fritz.box */
static int s_dns_tries;
static int s_retry;                             /* consecutive failed connection attempts (reconnect back-off) */
static int s_eco_applied = -1;                  /* eco profile the WiFi driver was configured with */

bool net_have_ip(void) { return s_have_ip; }

uint32_t net_ip4(void)
{
    esp_netif_ip_info_t ip;
    return s_netif && esp_netif_get_ip_info(s_netif, &ip) == ESP_OK ? ip.ip.addr : 0;
}

/* Low-power profile. CPU frequency scaling only: NO automatic light sleep, because the S-Link receiver time-stamps the bus
 * edges in a GPIO interrupt and a light-sleep wake-up (hundreds of microseconds) would corrupt the 600/1200/2400 us bit timing.
 * The big saving is the WiFi radio (modem sleep), configured in wifi_apply(). */
#if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32C5
#define BOOST_MHZ 240
#else
#define BOOST_MHZ 160
#endif
#define BOOST_US (30 * 1000000LL)
static bool s_boost, s_boost_ps;                  /* boost running; the WiFi power saving was lightened by it */

static void power_apply(void)
{
    esp_pm_config_t pm = { .max_freq_mhz = s_boost ? BOOST_MHZ : g_set.eco ? 80 : CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
                           .min_freq_mhz = g_set.eco ? 40 : CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
                           .light_sleep_enable = false };
    esp_pm_configure(&pm);                      /* ESP_ERR_NOT_SUPPORTED when CONFIG_PM_ENABLE is off: harmless */
}

/* ---- WiFi 6 Target Wake Time -------------------------------------------------------------------------------------
 * With an individual TWT agreement the radio sleeps for the whole agreed interval instead of waking for every beacon:
 * the biggest idle saving a station can get. Requested after the connection when the eco profile is on and the access
 * point is a WiFi 6 one. The interval trades power for command latency: 500 ms here, awake for 20 ms each time. */
#if SOC_WIFI_HE_SUPPORT
static volatile int s_twt_state = NET_TWT_OFF;
#else
static volatile int s_twt_state = NET_TWT_NO_CHIP;
#endif
static volatile unsigned s_twt_ms;

int net_twt_state(unsigned *interval_ms)
{
    if (interval_ms) *interval_ms = s_twt_ms;
    return s_twt_state;
}

#if SOC_WIFI_HE_SUPPORT
#define TWT_WAKE_INVL_MANT  15625u         /* interval = mantissa x 2^exponent microseconds = 15625 x 32 = 500 ms */
#define TWT_WAKE_INVL_EXPN  5
#define TWT_MIN_WAKE_DURA   78             /* in units of 256 us: ~20 ms awake per interval */

static void twt_request(void)
{
    s_twt_ms = 0;
    if (!g_set.eco) { s_twt_state = NET_TWT_OFF; return; }
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || !ap.phy_11ax) { s_twt_state = NET_TWT_NO_AP; return; }
    wifi_twt_setup_config_t c = {
        .setup_cmd = TWT_REQUEST, .trigger = 0, .flow_type = 0 /* announced */, .flow_id = 0,
        .wake_invl_expn = TWT_WAKE_INVL_EXPN, .wake_invl_mant = TWT_WAKE_INVL_MANT, .min_wake_dura = TWT_MIN_WAKE_DURA,
        .twt_id = 0, .timeout_time_ms = 5000,
    };
    s_twt_state = esp_wifi_sta_itwt_setup(&c) == ESP_OK ? NET_TWT_PENDING : NET_TWT_REFUSED;   /* the result arrives as an event */
}
#endif

static void notify(uint32_t bits)
{
    if (s_task) xTaskNotify(s_task, bits, eSetBits);
}

void net_notify_state(void) { notify(NB_STATE); ble_nus_state_changed(); matter_report(); }
void net_notify_ws_client(void) { notify(NB_WS); }

static void rc_timer_cb(void *arg)
{
    if (s_wifi_started) esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) esp_wifi_connect();
        else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_have_ip = false;
#if SOC_WIFI_HE_SUPPORT
            s_twt_state = NET_TWT_OFF; s_twt_ms = 0;        /* agreements die with the association */
#endif
            if (s_wifi_started) {               /* back off 3, 6, 12, 24, 48, 60 s: an absent AP must not keep the radio scanning */
                uint64_t us = 3000000ull << (s_retry < 5 ? s_retry : 5);
                if (us > 60000000ull) us = 60000000ull;
                s_retry++;
                esp_timer_start_once(s_rc_timer, us);
            }
        }
#if SOC_WIFI_HE_SUPPORT
        else if (id == WIFI_EVENT_ITWT_SETUP) {
            const wifi_event_sta_itwt_setup_t *s = data;
            if (s->status == 1) {                           /* 1 = success (see the ESP-IDF itwt example) */
                s_twt_ms = (unsigned)(((uint64_t)s->config.wake_invl_mant << s->config.wake_invl_expn) / 1000u);
                s_twt_state = NET_TWT_ACTIVE;
            } else { s_twt_ms = 0; s_twt_state = NET_TWT_REFUSED; }
        } else if (id == WIFI_EVENT_ITWT_TEARDOWN) { s_twt_state = NET_TWT_OFF; s_twt_ms = 0; }
#endif
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_ip = ((ip_event_got_ip_t *)data)->ip_info.ip;
        s_have_ip = true;
        s_retry = 0;
        s_dns_name[0] = 0; s_dns_tries = 0;
#if SOC_WIFI_HE_SUPPORT
        twt_request();
#endif
        notify(NB_APPLY);
    }
}

static void wifi_ensure_init(void)
{
    if (s_wifi_inited) return;
    esp_netif_init();
    esp_event_loop_create_default();            /* ESP_ERR_INVALID_STATE if it already exists: fine */
    s_netif = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);     /* credentials live in our own NVS keys */
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20);   /* 20 MHz channel: less radio time and current than HT40 */
#if SOC_WIFI_HE_SUPPORT
    esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AX);   /* needed for TWT */
#endif
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    const esp_timer_create_args_t ta = { .callback = rc_timer_cb, .name = "wifi_rc" };
    esp_timer_create(&ta, &s_rc_timer);
    s_wifi_inited = true;
}

/* WiFi power parameters: the explicit settings (TXPOWER / WIFIPS / LISTEN) win, "auto" follows the eco profile */
static int eff_txq(void) { return g_set.txp ? g_set.txp * 4 : (g_set.eco ? 44 : 80); }   /* quarter dBm: 11 dBm in eco (plenty at home), 20 otherwise */
static wifi_ps_type_t eff_ps(void)
{
    switch (g_set.wps) {
    case 1: return WIFI_PS_NONE;
    case 2: return WIFI_PS_MIN_MODEM;
    case 3: return WIFI_PS_MAX_MODEM;
    default:
        if (g_set.matter && matter_available()) return WIFI_PS_MIN_MODEM; /* Matter: the radio wakes at every DTIM beacon (the controller's UDP requests were retried after 300 ms with the maximum sleep). NOT "none": the radio always on took the S3 from 60 to 90 C */
        return g_set.eco ? WIFI_PS_MAX_MODEM : WIFI_PS_MIN_MODEM;
    }
}
/* HTTPS is slow on an idle low-power profile: the handshake is pure CPU (80 MHz in eco) and every round trip waits for the radio (maximum modem sleep).
 * While it is in use, and 30 s after, the CPU goes to its maximum and the radio wakes at every beacon (minimum modem sleep: "none" is not allowed with Bluetooth). */
static SemaphoreHandle_t s_boost_mtx;
static esp_timer_handle_t s_boost_tmr;

static void boost_end(void *arg)
{
    xSemaphoreTake(s_boost_mtx, portMAX_DELAY);
    if (!esp_timer_is_active(s_boost_tmr)) {              /* not asked again in the meantime */
        s_boost = false;
        power_apply();
        wifi_ps_type_t cur;
        if (s_boost_ps && esp_wifi_get_ps(&cur) == ESP_OK && cur == WIFI_PS_MIN_MODEM) esp_wifi_set_ps(eff_ps());
        s_boost_ps = false;
    }
    xSemaphoreGive(s_boost_mtx);
}

void net_boost(void)
{
    if (!s_boost_mtx) return;
    xSemaphoreTake(s_boost_mtx, portMAX_DELAY);
    esp_timer_stop(s_boost_tmr);
    esp_timer_start_once(s_boost_tmr, BOOST_US);
    if (!s_boost) {
        s_boost = true;
        power_apply();
        wifi_ps_type_t cur;
        if (s_wifi_started && esp_wifi_get_ps(&cur) == ESP_OK && cur == WIFI_PS_MAX_MODEM) s_boost_ps = esp_wifi_set_ps(WIFI_PS_MIN_MODEM) == ESP_OK;
    }
    xSemaphoreGive(s_boost_mtx);
}

static int eff_listen(void) { return g_set.lis ? g_set.lis : (g_set.eco ? 3 : 0); }
static int pw_key(void) { return (int)g_set.eco | (g_set.txp << 1) | (g_set.wps << 8) | (g_set.lis << 10); }

static volatile bool s_suspended;                 /* going to sleep: nothing runs */
static uint8_t s_on[SVC_N];                       /* interfaces / functions started by net_apply (the RAM of each is measured at its first start) */
static bool s_wifi_pend;                           /* WiFi started, its RAM is measured when the IP address arrives */
static bool s_mdns_measure;

static void wifi_apply(bool want)
{
    if (want) {
        if (!s_wifi_started && !s_wifi_pend) { svc_mark(SVC_WIFI); s_wifi_pend = true; }
        wifi_ensure_init();
        bool changed = strcmp(s_ap_ssid, g_set.ssid) || strcmp(s_ap_pass, g_set.pass) || s_eco_applied != pw_key();
        if (changed) s_retry = 0;
        wifi_config_t wc = {0};
        wc.sta.listen_interval = eff_listen();   /* eco: wake for every 3rd beacon (~300 ms) instead of every DTIM */
        strncpy((char *)wc.sta.ssid, g_set.ssid, sizeof wc.sta.ssid - 1);
        strncpy((char *)wc.sta.password, g_set.pass, sizeof wc.sta.password - 1);
        wc.sta.threshold.authmode = g_set.pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
        wc.sta.pmf_cfg.capable = true;
        esp_wifi_set_config(WIFI_IF_STA, &wc);
        esp_netif_set_hostname(s_netif, g_set.host);
        if (!s_wifi_started) {
            esp_wifi_start();                   /* STA_START event -> connect */
            s_wifi_started = true;
        } else if (changed) {
            esp_timer_stop(s_rc_timer);
            esp_wifi_disconnect();              /* DISCONNECTED event -> reconnect with the new credentials */
        }
        esp_wifi_set_ps(eff_ps());
        esp_wifi_set_max_tx_power(eff_txq());
        s_eco_applied = pw_key();
        strcpy(s_ap_ssid, g_set.ssid);
        strcpy(s_ap_pass, g_set.pass);
    } else if (s_wifi_started) {
        s_wifi_started = false;
        s_wifi_pend = false; svc_clear(SVC_WIFI);
        s_have_ip = false;
        esp_timer_stop(s_rc_timer);
        esp_wifi_stop();
        s_ap_ssid[0] = s_ap_pass[0] = 0;
    }
}

static void mdns_apply(bool want_web, bool want_app)
{
    if (!s_have_ip) return;
    if (!s_mdns_inited) {
        svc_mark(SVC_MDNS);
        if (mdns_init() != ESP_OK) return;
        s_mdns_inited = true;
        s_mdns_measure = true;
    }
    mdns_hostname_set(g_set.host);
    mdns_instance_name_set("S-Link bridge");
    if (want_web && !s_mdns_web) { mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0); s_mdns_web = true; }
    if (!want_web && s_mdns_web) { mdns_service_remove("_http", "_tcp"); s_mdns_web = false; }
    bool want_tls = want_web && g_set.https && web_https_running();
    if (want_tls && !s_mdns_tls) { mdns_service_add(NULL, "_https", "_tcp", 443, NULL, 0); s_mdns_tls = true; }
    if (!want_tls && s_mdns_tls) { mdns_service_remove("_https", "_tcp"); s_mdns_tls = false; }
    if (want_app && !s_mdns_app) { mdns_service_add(NULL, "_slink", "_tcp", 2323, NULL, 0); s_mdns_app = true; }
    if (!want_app && s_mdns_app) { mdns_service_remove("_slink", "_tcp"); s_mdns_app = false; }
    if (s_mdns_measure) { s_mdns_measure = false; svc_done(SVC_MDNS); }
}

/* start (or keep) a service; the first time, measure the RAM it takes (svcmem.h); stop it when it is no longer wanted */
#define SVC(id, want, start, stop) do { \
    if (want) { bool first_ = !s_on[id]; if (first_) svc_mark(id); start; if (first_) { s_on[id] = 1; vTaskDelay(pdMS_TO_TICKS(250)); svc_done(id); } } \
    else { stop; if (s_on[id]) { s_on[id] = 0; svc_clear(id); } } } while (0)

void net_apply(void)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);

    power_apply();
    SVC(SVC_BLE, !s_suspended && g_set.ble && !(g_set.matter && matter_available()), ble_nus_start(), ble_nus_stop());   /* Matter has the Bluetooth host (commissioning) */

    bool want_wifi = !s_suspended && NET_WANTED && g_set.ssid[0];
    wifi_apply(want_wifi);
    if (s_have_ip && s_wifi_pend) { s_wifi_pend = false; svc_done(SVC_WIFI); }            /* before the services below start */

    bool up = want_wifi && s_have_ip;
    SVC(SVC_WEB, up && g_set.web, web_start(), web_stop());
    SVC(SVC_APP, up && g_set.app, tcp_srv_start(), tcp_srv_stop());
    SVC(SVC_SLKE, up && g_set.slinke, slinke_start(), slinke_stop());
    SVC(SVC_HUE, up && g_set.hue && g_set.web, hue_start(), hue_stop());

    char snap[sizeof s_mqtt_applied];
    snprintf(snap, sizeof snap, "%s\n%s\n%s", g_set.mqtt_uri, g_set.mqtt_user, g_set.mqtt_pass);
    if (up && g_set.app && g_set.mqtt_uri[0]) {
        if (mqtt_bridge_running() && strcmp(snap, s_mqtt_applied)) mqtt_bridge_stop();   /* settings changed: restart */
        if (!mqtt_bridge_running()) { svc_mark(SVC_MQTT); mqtt_bridge_start(); strcpy(s_mqtt_applied, snap); vTaskDelay(pdMS_TO_TICKS(250)); svc_done(SVC_MQTT); }
    } else { mqtt_bridge_stop(); svc_clear(SVC_MQTT); }

    mdns_apply(up && g_set.web, up && g_set.app);
    xSemaphoreGive(s_mtx);
    notify(NB_NET);
}

void net_suspend(bool on)
{
    s_suspended = on;
    net_apply();
}

void net_status(char *b, size_t n)
{
    size_t k = 0;
    #define P(...) do { if (k < n) k += (size_t)snprintf(b + k, n - k, __VA_ARGS__); } while (0)
    if (!g_set.ssid[0]) P("WIFI  no network set (WIFI <ssid> <password>)\r\n");
    else if (!NET_WANTED) P("WIFI  \"%s\" saved, idle (turns on with WEB ON or APP ON)\r\n", g_set.ssid);
    else if (s_have_ip) {
        wifi_ap_record_t ap;
        int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
        P("WIFI  \"%s\" connected, IP " IPSTR ", RSSI %d dBm, host %s.local%s%s\r\n", g_set.ssid, IP2STR(&s_ip), rssi, g_set.host, s_dns_name[0] ? ", DNS name " : "", s_dns_name);
    } else P("WIFI  \"%s\" connecting...\r\n", g_set.ssid);
    P("BLE   %s%s\r\n", g_set.ble ? "ON" : "OFF", !g_set.ble ? "" : (g_set.matter && matter_available()) ? ", taken by Matter (pairing only)" : ble_nus_connected() ? ", client connected" : ", advertising as S-Link-xxxx");
    if (g_set.web) {
        if (s_have_ip) P("WEB   ON  http://" IPSTR "/  http://%s.local/\r\n", IP2STR(&s_ip), g_set.host);
        else P("WEB   ON  (waiting for WiFi)\r\n");
    } else P("WEB   OFF\r\n");
    if (g_set.app) {
        P("APP   ON  tcp %d client(s) on port 2323; MQTT %s", tcp_srv_clients(),
          !g_set.mqtt_uri[0] ? "not configured (MQTT <uri>)" : mqtt_bridge_connected() ? "connected" : "connecting...");
        if (g_set.mqtt_uri[0]) P(" (%s)", g_set.mqtt_uri);
        P("\r\n");
    } else P("APP   OFF\r\n");
    if (g_set.slinke) P("SLKE  ON  Slink-e protocol on tcp port 2325, %d client(s), %s\r\n", slinke_clients(), g_set.slinke_tx ? "sending allowed" : "read-only (SLINKETX ON to allow sending)");
    else P("SLKE  OFF\r\n");
    P("HTTPS %s%s\r\n", g_set.https ? "ON  port 443, CA at /ca.crt" : "OFF", g_set.https && !web_https_running() ? " (not running: web portal off, or the certificate could not be made)" : "");
    #undef P
    while (k >= 2 && b[k - 1] == '\n') { b[--k] = 0; if (k && b[k - 1] == '\r') b[--k] = 0; }   /* no trailing CRLF */
}

static size_t jstr(char *b, size_t sz, const char *s)   /* append a JSON string literal */
{
    size_t n = 0;
    if (n < sz) b[n++] = '"';
    for (; *s && n + 7 < sz; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { b[n++] = '\\'; b[n++] = (char)c; }
        else if (c < 32 || c > 126) b[n++] = '?';
        else b[n++] = (char)c;
    }
    if (n < sz) b[n++] = '"';
    if (n < sz) b[n] = 0;
    return n;
}

static size_t net_json(char *b, size_t sz)
{
    size_t n = 0;
    #define P(...) do { if (n < sz) n += (size_t)snprintf(b + n, sz - n, __VA_ARGS__); } while (0)
    #define J(str) do { if (n < sz) n += jstr(b + n, sz - n, (str)); } while (0)
    const char *wifi = !g_set.ssid[0] ? "none" : !NET_WANTED ? "idle" : s_have_ip ? "connected" : "connecting";
    wifi_ap_record_t ap;
    int rssi = s_have_ip && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    P("{\"t\":\"net\",\"ble\":%d,\"web\":%d,\"app\":%d,\"eco\":%d,\"sleep\":%d,\"bleConn\":%d,\"bleCustom\":%d,\"blePw\":%d,\"bleName\":", g_set.ble, g_set.web, g_set.app, g_set.eco, (int)g_set.sleep_mode, ble_nus_connected(), g_set.ble_name[0] != 0, g_set.ble_pass[0] != 0);
    J(ble_nus_name());
    P(",\"proto\":%d,\"rsTx\":%d,\"rsRx\":%d,\"rsMin\":%d,\"rsMax\":%d,\"wake\":%d,\"rsBc\":%d", (int)rs232_active(), g_set.rs_tx, g_set.rs_rx, g_set.rs_dbmin, g_set.rs_dbmax, g_set.wake_gpio, (int)g_set.rs_bcast);
    { char bm[20], wm[20]; uint8_t m[6] = {0}; ble_nus_mac(bm, sizeof bm); esp_read_mac(m, ESP_MAC_WIFI_STA);
      snprintf(wm, sizeof wm, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]); P(",\"bleMac\":\"%s\",\"wifiMac\":\"%s\"", bm, wm); }
    P(",\"wifi\":\"%s\",\"rssi\":%d,\"ip\":\"", wifi, rssi);
    if (s_have_ip) P(IPSTR, IP2STR(&s_ip));
    P("\",\"dns\":"); J(s_dns_name);
    P(",\"ssid\":"); J(g_set.ssid);
    P(",\"host\":"); J(g_set.host);
    P(",\"mqtt\":"); J(g_set.mqtt_uri);
    P(",\"mqttUser\":"); J(g_set.mqtt_user);
    P(",\"mqttOk\":%d,\"tcp\":%d,\"slke\":%d,\"slkeTx\":%d,\"slkeN\":%d,\"https\":%d,\"hue\":%d,\"hueMax\":%d,\"hueName\":", mqtt_bridge_connected(), tcp_srv_clients(), g_set.slinke, g_set.slinke_tx, slinke_clients(), g_set.https && web_https_running(), g_set.hue, g_set.hue_max ? g_set.hue_max : 30);
    J(g_set.hue_name);
    if (matter_available()) { char mj[420]; size_t ml = matter_json(mj, sizeof mj); if (ml) P("%s", mj); }
    P("}");
    #undef P
    #undef J
    return n < sz ? n : sz - 1;
}

size_t net_json_get(char *b, size_t sz) { return net_json(b, sz); }

size_t net_svc_json(char *b, size_t n)
{
    uint8_t on[SVC_N] = {0};
    on[SVC_BLE] = ble_nus_running(); on[SVC_WIFI] = s_wifi_started; on[SVC_MDNS] = s_mdns_inited; on[SVC_WEB] = web_running(); on[SVC_HTTPS] = web_https_running();
    on[SVC_HUE] = hue_running(); on[SVC_APP] = s_on[SVC_APP]; on[SVC_SLKE] = s_on[SVC_SLKE]; on[SVC_MQTT] = mqtt_bridge_running(); on[SVC_MATTER] = matter_running();
    return svc_json(b, n, on);
}

/* decode a (possibly compressed) DNS name starting at off into dotted text; returns false on malformed data */
static bool dns_name(const uint8_t *m, int len, int off, char *out, size_t sz)
{
    size_t o = 0; int jumps = 0;
    while (off < len) {
        int l = m[off];
        if (l == 0) { if (o) out[o - 1] = 0; else out[0] = 0; return o > 0; }
        if ((l & 0xC0) == 0xC0) { if (off + 1 >= len || ++jumps > 8) return false; off = ((l & 0x3F) << 8) | m[off + 1]; continue; }
        if (off + 1 + l > len || o + (size_t)l + 1 >= sz) return false;
        memcpy(out + o, m + off + 1, (size_t)l); o += (size_t)l; out[o++] = '.';
        off += 1 + l;
    }
    return false;
}

/* reverse DNS (PTR) of our own address, asked to the DNS server given by DHCP: lwIP has no getnameinfo(), so the query is built here */
static bool ptr_query(uint32_t a, char *name, size_t nsz, int ms)
{
    esp_netif_dns_info_t di;
    if (!s_netif || esp_netif_get_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &di) != ESP_OK || di.ip.type != ESP_IPADDR_TYPE_V4 || !di.ip.u_addr.ip4.addr) return false;
    uint8_t q[96], r[512];
    int n = 0;
    /* a: network order, first octet in the low byte */
    q[n++] = 0x5A; q[n++] = 0x17; q[n++] = 0x01; q[n++] = 0x00; q[n++] = 0; q[n++] = 1; memset(q + n, 0, 6); n += 6;
    for (int i = 3; i >= 0; i--) {
        char d[4]; int l = snprintf(d, sizeof d, "%u", (unsigned)((a >> (8 * i)) & 0xFF));
        q[n++] = (uint8_t)l; memcpy(q + n, d, (size_t)l); n += l;
    }
    static const char tail[] = "\x07in-addr\x04" "arpa";
    memcpy(q + n, tail, sizeof tail - 1); n += (int)sizeof tail - 1;
    q[n++] = 0; q[n++] = 0; q[n++] = 12; q[n++] = 0; q[n++] = 1;          /* QTYPE PTR, QCLASS IN */
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return false;
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = di.ip.u_addr.ip4.addr };
    int len = -1;
    if (sendto(fd, q, (size_t)n, 0, (struct sockaddr *)&sa, sizeof sa) == n) len = recv(fd, r, sizeof r, 0);
    close(fd);
    if (len < 12 || r[0] != 0x5A || r[1] != 0x17 || (r[3] & 0x0F) != 0) return false;
    int an = (r[6] << 8) | r[7], off = 12;
    while (off < len && r[off]) off += (r[off] & 0xC0) == 0xC0 ? 2 : 1 + r[off];     /* question name */
    off += 5;                                                                           /* root label + QTYPE + QCLASS */
    for (int i = 0; i < an && off + 12 <= len; i++) {
        while (off < len && r[off] && (r[off] & 0xC0) != 0xC0) off += 1 + r[off];
        off += (off < len && (r[off] & 0xC0) == 0xC0) ? 2 : 1;
        if (off + 10 > len) return false;
        int type = (r[off] << 8) | r[off + 1], rl = (r[off + 8] << 8) | r[off + 9];
        off += 10;
        if (type == 12 && dns_name(r, len, off, name, nsz)) return true;
        off += rl;
    }
    return false;
}

static void ptr_lookup(void) { ptr_query(s_ip.addr, s_dns_name, sizeof s_dns_name, 1000); }

/* The TCP/IP clients: every connected socket with its peer (getpeername), grouped by peer and local port. The name is the router's reverse DNS (a cache of the last
 * answers, failures too, so that a client the router does not know does not cost a query at every call). Sockets we opened ourselves (MQTT, OTA...) have a local port
 * that is not one of ours: the page shows them as outgoing. {"t":"clients","c":[["ip","name",local port,remote port,count],...]} */
typedef struct { uint32_t ip; char name[40]; int64_t at; } ptrc_t;
static ptrc_t s_ptrc[8];
static const char *ptr_cached(uint32_t ip)
{
    int64_t now = esp_timer_get_time() / 1000000;
    int oldest = 0;
    for (int i = 0; i < 8; i++) {
        if (s_ptrc[i].at && s_ptrc[i].ip == ip && now - s_ptrc[i].at < 600) return s_ptrc[i].name;
        if (s_ptrc[i].at < s_ptrc[oldest].at) oldest = i;
    }
    ptrc_t *c = &s_ptrc[oldest];
    c->ip = ip; c->name[0] = 0; c->at = now ? now : 1;
    if (!ptr_query(ip, c->name, sizeof c->name, 400)) c->name[0] = 0;
    return c->name;
}
size_t clients_json(char *b, size_t sz)
{
    typedef struct { uint32_t ip4; char ip[46]; int lp, rp, n; } cl_t;
    cl_t c[14]; int nc = 0;
    for (int fd = LWIP_SOCKET_OFFSET; fd < LWIP_SOCKET_OFFSET + CONFIG_LWIP_MAX_SOCKETS && nc < 14; fd++) {
        struct sockaddr_storage pa, la; socklen_t pl = sizeof pa, ll = sizeof la;
        if (getpeername(fd, (struct sockaddr *)&pa, &pl) != 0 || getsockname(fd, (struct sockaddr *)&la, &ll) != 0) continue;
        cl_t x = {0};
        if (pa.ss_family == AF_INET) {
            struct sockaddr_in *p = (struct sockaddr_in *)&pa; x.ip4 = p->sin_addr.s_addr; x.rp = ntohs(p->sin_port);
            x.lp = ntohs(((struct sockaddr_in *)&la)->sin_port);
            inet_ntop(AF_INET, &p->sin_addr, x.ip, sizeof x.ip);
        }
#if LWIP_IPV6
        else if (pa.ss_family == AF_INET6) {
            struct sockaddr_in6 *p = (struct sockaddr_in6 *)&pa; x.rp = ntohs(p->sin6_port); x.lp = ntohs(((struct sockaddr_in6 *)&la)->sin6_port);
            const uint8_t *a = p->sin6_addr.s6_addr;
            static const uint8_t m4[12] = {0,0,0,0,0,0,0,0,0,0,0xFF,0xFF};
            if (!memcmp(a, m4, 12)) { memcpy(&x.ip4, a + 12, 4); inet_ntop(AF_INET, a + 12, x.ip, sizeof x.ip); }
            else inet_ntop(AF_INET6, &p->sin6_addr, x.ip, sizeof x.ip);
        }
#endif
        else continue;
        int k = 0;
        while (k < nc && !(!strcmp(c[k].ip, x.ip) && c[k].lp == x.lp && (c[k].lp == 80 || c[k].lp == 443 || c[k].lp == 2323 || c[k].lp == 2325 || c[k].rp == x.rp))) k++;
        if (k < nc) c[k].n++; else { x.n = 1; c[nc++] = x; }
    }
    size_t o = 0;
    #define PC(...) do { if (o < sz) { int w_ = snprintf(b + o, sz - o, __VA_ARGS__); if (w_ > 0) o += (size_t)w_; } } while (0)
    PC("{\"t\":\"clients\",\"c\":[");
    for (int i = 0; i < nc; i++) {
        PC("%s[\"%s\",\"", i ? "," : "", c[i].ip);
        if (c[i].ip4) for (const char *q = ptr_cached(c[i].ip4); *q; q++) if (*q != '"' && *q != '\\' && (unsigned char)*q >= 32) PC("%c", *q);
        PC("\",%d,%d,%d]", c[i].lp, c[i].rp, c[i].n);
    }
    PC("]}");
    #undef PC
    return o < sz ? o : sz - 1;
}

static void net_task(void *arg)
{
    const size_t bsz = 1800;
    char *buf = mem_alloc(bsz);
    configASSERT(buf);
    for (;;) {
        uint32_t bits = 0;
        if (xTaskNotifyWait(0, 0xFFFFFFFF, &bits, pdMS_TO_TICKS(5000)) != pdTRUE) bits = NB_NET;   /* periodic refresh */
        if (bits & NB_APPLY) { net_apply(); bits |= NB_NET; }
        if (bits & (NB_STATE | NB_WS)) {
            vTaskDelay(pdMS_TO_TICKS(60));                          /* coalesce bursts of frames */
            { uint32_t more = 0; xTaskNotifyWait(0, 0xFFFFFFFF, &more, 0); bits |= more; }
            size_t n = state_json(buf, bsz, cli_vol_pct(), cli_vol_x10());
            web_push(buf, n);
            mqtt_bridge_push(buf, n);
            if (bits & NB_WS) {                                      /* new web client: send it the tables too */
                n = state_presets_json(buf, bsz);
                web_push(buf, n);
                n = cli_stations_json(buf, bsz);
                web_push(buf, n);
                bits |= NB_NET;
            }
        }
        if (s_have_ip && !s_dns_name[0] && s_dns_tries < 4) {          /* the name is not pushed by anyone: ask for it, a few times after getting the IP */
            s_dns_tries++; ptr_lookup();
            if (s_dns_name[0]) bits |= NB_NET;
        }
        if ((bits & NB_NET) && web_running()) {
            size_t n = net_json(buf, bsz);
            web_push(buf, n);
        }
    }
}

void net_init(void)
{
    s_mtx = xSemaphoreCreateMutex();
    const esp_timer_create_args_t boost = { .callback = boost_end, .name = "boost" };
    if (esp_timer_create(&boost, &s_boost_tmr) == ESP_OK) s_boost_mtx = xSemaphoreCreateMutex();
    state_set_listener(net_notify_state);
    xTaskCreate(net_task, "slink_net", mem_stack(5632, 4608), NULL, 4, &s_task);   /* internal (it writes the settings): wider where the PSRAM frees the RAM */
    net_apply();
}
