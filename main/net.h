#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Network layer: WiFi (STA only), mDNS and the optional services, all driven by the persistent settings
 * (g_set.ble / g_set.web / g_set.app, WiFi and MQTT credentials). */

void net_init(void);                        /* after cli_start(): applies the saved settings */
void net_apply(void);                       /* re-read g_set and start/stop BLE, WiFi and services accordingly */
void net_suspend(bool on);                  /* going to sleep (power.c): everything off, and back; not saved */
void net_status(char *buf, size_t n);       /* multi-line human readable status (CRLF separated) */
bool net_have_ip(void);
uint32_t net_ip4(void);                     /* IPv4 address in network byte order (0 = none) */
void net_notify_state(void);                /* state changed: wake the publisher (any task) */
void net_boost(void);                       /* HTTPS in use: CPU at full speed and a lighter WiFi power saving for the next 30 s */
void net_notify_ws_client(void);            /* a WebSocket client connected: send it everything */

/* WiFi 6 Target Wake Time (individual TWT). Only chips with WiFi 6 (ESP32-C6/C5/C61) can use it; on ESP32-C3/S3 the
 * state is always NET_TWT_NO_CHIP and none of the TWT code is compiled in. */
enum { NET_TWT_NO_CHIP = 0, NET_TWT_OFF, NET_TWT_NO_AP, NET_TWT_PENDING, NET_TWT_ACTIVE, NET_TWT_REFUSED };
int net_twt_state(unsigned *interval_ms);   /* NET_TWT_*; interval_ms = agreed wake interval when ACTIVE (else 0) */

/* services (idempotent start/stop; called by net.c) */
void web_start(void);
void web_stop(void);
bool web_running(void);
bool web_https_running(void);
void web_push(const char *json, size_t n);  /* queue a JSON text frame for every WebSocket client (non blocking) */
int  web_clients(void);                     /* WebSocket clients connected now */
size_t stats_json(char *buf, size_t sz);    /* {"t":"stats",...}: device statistics, read on request (stats.c) */

#include "slinke.h"
void hue_start(void);                       /* Philips Hue "bridge": SSDP answers (the HTTP part is on the web server, hue_register) */
void hue_stop(void);
bool hue_running(void);
void hue_register(void *httpd_handle);      /* registers its URIs on the web server (port 80) */
void tcp_srv_start(void);
void tcp_srv_stop(void);
int  tcp_srv_clients(void);

void mqtt_bridge_start(void);
void mqtt_bridge_stop(void);
bool mqtt_bridge_running(void);
bool mqtt_bridge_connected(void);
void mqtt_bridge_push(const char *json, size_t n);

void ble_nus_start(void);
void ble_nus_stop(void);
bool ble_nus_running(void);
bool ble_nus_connected(void);
const char *ble_nus_name(void);
void ble_nus_diag(char *out, size_t n);     /* counters of the Bluetooth link as text */
void ble_nus_auth_changed(void);            /* BLEPASS changed: the connection in progress ends, to be made again with the password */
void ble_nus_rename(void);                  /* BLENAME changed: advertise the new name */
void ble_nus_mac(char *out, size_t n);      /* Bluetooth address as text */
void ble_nus_state_changed(void);           /* tell the Bluetooth page (GitHub Pages) that the state changed */
size_t clients_json(char *buf, size_t sz);    /* {"t":"clients",...}: the TCP/IP clients connected now: ip, name (reverse DNS), local port, remote port, count (net.c) */
unsigned task_stack_size(const TaskStatus_t *t);   /* bytes of a task's stack, 0 = not known (tasks.c) */
size_t tasks_json(char *buf, size_t sz);      /* {"t":"tasks",...}: every task with CPU, stack margin and state (tasks.c) */
size_t net_svc_json(char *buf, size_t sz);  /* "svc":[[id,on,internal bytes,psram bytes],...], : what each interface / function took (svcmem.h), for the stats frame */
size_t net_json_get(char *buf, size_t sz);  /* {"t":"net",...}: interfaces and addresses, as the portal shows them */
