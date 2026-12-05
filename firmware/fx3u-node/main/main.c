/* fx3u-node: XIAO ESP32-C6 at the FX3U programming port. */
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "node.h"
#include "plc_port.h"
#include "sdkconfig.h"

static const char *TAG = "fx3u-node";

void app_main(void)
{
    /* PLC pins first: nothing may drive them during the rest of the start-up (D14/D15). */
    bool pins_ok = plc_port_init();

    /* XIAO ESP32-C6 RF switch: GPIO3 low = switch powered, GPIO14 low = on-board antenna. */
    gpio_set_direction(3, GPIO_MODE_OUTPUT);
    gpio_set_level(3, 0);
    gpio_set_direction(14, GPIO_MODE_OUTPUT);
    gpio_set_level(14, 0);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BASE);
    ESP_LOGI(TAG, "BOOT build=%s tx_wired=%d write_enable=%d base_mac=%02x:%02x:%02x:%02x:%02x:%02x pins=%s",
             FX_BUILD_ID, CONFIG_FX3U_TX_WIRED, CONFIG_FX3U_WRITE_ENABLE, mac[0], mac[1], mac[2], mac[3], mac[4],
             mac[5], pins_ok ? "OK" : "FAIL");
    node_start(pins_ok);
}
