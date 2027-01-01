#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "slink.h"
#include "cli.h"
#include "net.h"
#include "matter.h"
#include "settings.h"
#include "rs232.h"
#include "soc/soc_caps.h"
#if SOC_WIFI_SUPPORTED
#include "ota.h"
#endif

void app_main(void)
{
    cli_start();            /* USB console first: banner shows even if S-Link init fails */
    int rc = slink_init();
    rs232_start();          /* the other link to the amplifier, when PROTO RS232 is saved */
    if (rc != 0) {
        cli_report_error("ERR slink_init failed");
        return;
    }
    cli_start_rx();
    net_init();             /* BLE / WiFi / web / app interface, as saved in the settings */
    matter_start();         /* Matter, in the build that has it and when MATTER is on */
#if SOC_WIFI_SUPPORTED
    ota_confirm_start();    /* a firmware installed over the air must prove itself, or the bootloader goes back to the previous one */
#endif
    slink_set_pad(g_set.pad);   /* saved electrical mode of the bus pin (settings are loaded by now) */
}
