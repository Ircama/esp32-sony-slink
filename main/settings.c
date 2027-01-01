#include <string.h>
#include "settings.h"
#include "nvs.h"
#include "soc/soc_caps.h"
#include "sdkconfig.h"

settings_t g_set;

static void get_str(nvs_handle_t h, const char *key, char *dst, size_t sz, const char *def)
{
    size_t n = sz;
    if (nvs_get_str(h, key, dst, &n) != ESP_OK) { strncpy(dst, def, sz - 1); dst[sz - 1] = 0; }
}

void settings_load(void)
{
    memset(&g_set, 0, sizeof g_set);
    g_set.eco = true;
    g_set.rs_tx = CONFIG_SLINK_RS232_TX_GPIO; g_set.rs_rx = CONFIG_SLINK_RS232_RX_GPIO;
    g_set.wake_gpio = -1;
    g_set.rs_dbmin = -92; g_set.rs_dbmax = 0; g_set.rs_poll = 3;
    g_set.ota_pull = true;              /* downloads on request: allowed; pushes from outside: off until the user enables them */
#if !SOC_WIFI_SUPPORTED
    g_set.ble = true;                   /* no WiFi on this chip: BLE is the only wireless interface, on by default */
#endif
    g_set.vol_up = 420; g_set.vol_down = 445; g_set.vol_margin = 10;
    g_set.oplog_depth = 100;                       /* with PSRAM: 2000 (the log is in the PSRAM) */
#ifdef CONFIG_SPIRAM
    g_set.oplog_depth = 2000;
#endif
    g_set.oplog_mask = 127;
    g_set.hue_max = 30; g_set.matter_max = 30;          /* also on a device with an empty NVS (the namespace does not exist yet: nothing below runs) */
    nvs_handle_t h;
    if (nvs_open("slink", NVS_READONLY, &h) != ESP_OK) { strcpy(g_set.host, "slink"); return; }
    uint8_t v;
    if (nvs_get_u8(h, "ble", &v) == ESP_OK) g_set.ble = v;
    if (nvs_get_u8(h, "web", &v) == ESP_OK) g_set.web = v;
    if (nvs_get_u8(h, "app", &v) == ESP_OK) g_set.app = v;
    if (nvs_get_u8(h, "eco", &v) == ESP_OK) g_set.eco = v;
    if (nvs_get_u8(h, "slpm", &v) == ESP_OK && v <= 2) g_set.sleep_mode = v;
    if (nvs_get_u8(h, "proto", &v) == ESP_OK && v <= PROTO_RS232) g_set.proto = v;
    { int8_t i8; if (nvs_get_i8(h, "rstx", &i8) == ESP_OK) g_set.rs_tx = i8; if (nvs_get_i8(h, "rsrx", &i8) == ESP_OK) g_set.rs_rx = i8;
      int8_t lo, hi; if (nvs_get_i8(h, "rsmin", &lo) == ESP_OK && nvs_get_i8(h, "rsmax", &hi) == ESP_OK && lo < hi) { g_set.rs_dbmin = lo; g_set.rs_dbmax = hi; } }
    { int8_t w; if (nvs_get_i8(h, "wake", &w) == ESP_OK) g_set.wake_gpio = w; }
    if (nvs_get_u8(h, "rsbc", &v) == ESP_OK) g_set.rs_bcast = v != 0;
    if (nvs_get_u8(h, "rspoll", &v) == ESP_OK && v <= 60) g_set.rs_poll = v;
    get_str(h, "ssid", g_set.ssid, sizeof g_set.ssid, "");
    get_str(h, "pass", g_set.pass, sizeof g_set.pass, "");
    get_str(h, "host", g_set.host, sizeof g_set.host, "slink");
    get_str(h, "muri", g_set.mqtt_uri, sizeof g_set.mqtt_uri, "");
    get_str(h, "muser", g_set.mqtt_user, sizeof g_set.mqtt_user, "");
    get_str(h, "mpass", g_set.mqtt_pass, sizeof g_set.mqtt_pass, "");
    uint16_t w;
    if (nvs_get_u8(h, "pad", &v) == ESP_OK && v <= 2) g_set.pad = v;
    if (nvs_get_u16(h, "vup", &w) == ESP_OK && w >= 50 && w <= 2000) g_set.vol_up = w;
    if (nvs_get_u16(h, "vdn", &w) == ESP_OK && w >= 50 && w <= 2000) g_set.vol_down = w;
    if (nvs_get_u16(h, "vmg", &w) == ESP_OK && w <= 200) g_set.vol_margin = w;
    if (nvs_get_u8(h, "txp", &v) == ESP_OK && (v == 0 || (v >= 2 && v <= 20))) g_set.txp = v;
    if (nvs_get_u8(h, "wps", &v) == ESP_OK && v <= 3) g_set.wps = v;
    if (nvs_get_u8(h, "lis", &v) == ESP_OK && v <= 10) g_set.lis = v;
    get_str(h, "tapp", g_set.title_app, sizeof g_set.title_app, "");
    get_str(h, "tpg", g_set.title_page, sizeof g_set.title_page, "");
    if (nvs_get_u8(h, "pwas", &v) == ESP_OK) g_set.pwa_src = v > 2 ? 0 : v;
    get_str(h, "tpwa", g_set.title_pwa, sizeof g_set.title_pwa, "");
    get_str(h, "blen", g_set.ble_name, sizeof g_set.ble_name, "");
    if (nvs_get_u8(h, "pwav", &v) != ESP_OK && g_set.title_pwa[0]) g_set.pwa_src = 2;      /* before the choice existed a filled-in name always won */
    get_str(h, "ourl", g_set.ota_url, sizeof g_set.ota_url, "");
    get_str(h, "otok", g_set.ota_token, sizeof g_set.ota_token, "");
    get_str(h, "opw", g_set.ota_pass, sizeof g_set.ota_pass, "");
    if (nvs_get_u8(h, "opush", &v) == ESP_OK) g_set.ota_push = v;
    if (nvs_get_u8(h, "opull", &v) == ESP_OK) g_set.ota_pull = v;
    if (nvs_get_u8(h, "slke", &v) == ESP_OK) g_set.slinke = v;
    if (nvs_get_u8(h, "slktx", &v) == ESP_OK) g_set.slinke_tx = v;
    if (nvs_get_u8(h, "https", &v) == ESP_OK) g_set.https = v;
    if (nvs_get_u8(h, "hue", &v) == ESP_OK) g_set.hue = v;
    g_set.hue_max = 30; if (nvs_get_u8(h, "huemax", &v) == ESP_OK && v >= 1 && v <= 100) g_set.hue_max = v;
    get_str(h, "huen", g_set.hue_name, sizeof g_set.hue_name, "");
    get_str(h, "blepw", g_set.ble_pass, sizeof g_set.ble_pass, "");
    if (nvs_get_u8(h, "mtr", &v) == ESP_OK) g_set.matter = v;
    g_set.matter_max = 30; if (nvs_get_u8(h, "mtrmax", &v) == ESP_OK && v >= 1 && v <= 100) g_set.matter_max = v;
    get_str(h, "mtrn", g_set.matter_name, sizeof g_set.matter_name, "");
    { uint16_t d16; if (nvs_get_u16(h, "opld", &d16) == ESP_OK) g_set.oplog_depth = d16; if (nvs_get_u8(h, "opmk", &v) == ESP_OK) g_set.oplog_mask = v; }
    { uint32_t u = 0; uint16_t d = 0; if (nvs_get_u32(h, "mtrpin", &u) == ESP_OK) g_set.matter_pass = u; if (nvs_get_u16(h, "mtrdsc", &d) == ESP_OK) g_set.matter_disc = d; }
    nvs_close(h);
}

void settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open("slink", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "ble", g_set.ble);
    nvs_set_u8(h, "web", g_set.web);
    nvs_set_u8(h, "app", g_set.app);
    nvs_set_u8(h, "eco", g_set.eco);
    nvs_set_u8(h, "slpm", g_set.sleep_mode);
    nvs_set_u8(h, "proto", g_set.proto);
    nvs_set_i8(h, "rstx", g_set.rs_tx);
    nvs_set_i8(h, "rsrx", g_set.rs_rx);
    nvs_set_i8(h, "wake", g_set.wake_gpio);
    nvs_set_i8(h, "rsmin", g_set.rs_dbmin);
    nvs_set_i8(h, "rsmax", g_set.rs_dbmax);
    nvs_set_u8(h, "rspoll", g_set.rs_poll);
    nvs_set_u8(h, "rsbc", g_set.rs_bcast);
    nvs_set_str(h, "ssid", g_set.ssid);
    nvs_set_str(h, "pass", g_set.pass);
    nvs_set_str(h, "host", g_set.host);
    nvs_set_str(h, "muri", g_set.mqtt_uri);
    nvs_set_str(h, "muser", g_set.mqtt_user);
    nvs_set_str(h, "mpass", g_set.mqtt_pass);
    nvs_set_u8(h, "pad", g_set.pad);
    nvs_set_u16(h, "vup", g_set.vol_up);
    nvs_set_u16(h, "vdn", g_set.vol_down);
    nvs_set_u16(h, "vmg", g_set.vol_margin);
    nvs_set_u8(h, "txp", g_set.txp);
    nvs_set_u8(h, "wps", g_set.wps);
    nvs_set_u8(h, "lis", g_set.lis);
    nvs_set_str(h, "tapp", g_set.title_app);
    nvs_set_str(h, "tpg", g_set.title_page);
    nvs_set_u8(h, "pwas", g_set.pwa_src);
    nvs_set_u8(h, "pwav", 1);
    nvs_set_str(h, "tpwa", g_set.title_pwa);
    nvs_set_str(h, "blen", g_set.ble_name);
    nvs_set_str(h, "ourl", g_set.ota_url);
    nvs_set_str(h, "otok", g_set.ota_token);
    nvs_set_str(h, "opw", g_set.ota_pass);
    nvs_set_u8(h, "opush", g_set.ota_push);
    nvs_set_u8(h, "opull", g_set.ota_pull);
    nvs_set_u8(h, "slke", g_set.slinke);
    nvs_set_u8(h, "slktx", g_set.slinke_tx);
    nvs_set_u8(h, "https", g_set.https);
    nvs_set_u8(h, "hue", g_set.hue);
    nvs_set_u8(h, "huemax", g_set.hue_max);
    nvs_set_str(h, "huen", g_set.hue_name);
    nvs_set_str(h, "blepw", g_set.ble_pass);
    nvs_set_u8(h, "mtr", g_set.matter);
    nvs_set_u8(h, "mtrmax", g_set.matter_max);
    nvs_set_str(h, "mtrn", g_set.matter_name);
    nvs_set_u16(h, "opld", g_set.oplog_depth);
    nvs_set_u8(h, "opmk", g_set.oplog_mask);
    nvs_set_u32(h, "mtrpin", g_set.matter_pass);
    nvs_set_u16(h, "mtrdsc", g_set.matter_disc);
    nvs_commit(h);
    nvs_close(h);
}
