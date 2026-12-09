#include "network_config.h"
#include "wifi_app.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "system_globals.h"

static const char *TAG = "WIFI_APP";
static constexpr EventBits_t WIFI_CONNECTED_BIT = BIT0;
namespace net_cfg = leap_config::network;
static constexpr esp_err_t kProvisionOnlyCredentials = ESP_ERR_INVALID_STATE;

static EventGroupHandle_t s_wifi_event_group = nullptr;
static esp_netif_t *s_sta_netif = nullptr;
static esp_netif_t *s_ap_netif = nullptr;
static bool s_event_handlers_registered = false;
static bool s_wifi_driver_initialized = false;
static bool s_sta_auto_connect_enabled = false;
static portMUX_TYPE s_sta_credentials_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_sta_connected = false;
static char s_pending_sta_ssid[33] = {0};
static char s_pending_sta_password[65] = {0};
static char s_connected_sta_ssid[33] = {0};
static char s_connected_sta_password[65] = {0};

static void cache_pending_sta_credentials(const char *ssid, const char *password) {
    portENTER_CRITICAL(&s_sta_credentials_lock);
    snprintf(s_pending_sta_ssid, sizeof(s_pending_sta_ssid), "%s", ssid);
    snprintf(s_pending_sta_password, sizeof(s_pending_sta_password), "%s", password);
    portEXIT_CRITICAL(&s_sta_credentials_lock);
}

static void mark_sta_connected_credentials(void) {
    portENTER_CRITICAL(&s_sta_credentials_lock);
    snprintf(s_connected_sta_ssid, sizeof(s_connected_sta_ssid), "%s", s_pending_sta_ssid);
    snprintf(s_connected_sta_password, sizeof(s_connected_sta_password), "%s", s_pending_sta_password);
    s_sta_connected = s_connected_sta_ssid[0] != '\0';
    portEXIT_CRITICAL(&s_sta_credentials_lock);
}

static void clear_connected_sta_credentials(void) {
    portENTER_CRITICAL(&s_sta_credentials_lock);
    s_sta_connected = false;
    s_connected_sta_ssid[0] = '\0';
    s_connected_sta_password[0] = '\0';
    portEXIT_CRITICAL(&s_sta_credentials_lock);
}

static esp_err_t load_saved_sta_credentials(char *ssid, size_t ssid_size,
                                            char *password, size_t password_size) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(net_cfg::kWifiCfgNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t provision_only = 0;
    err = nvs_get_u8(handle, net_cfg::kWifiCfgProvisionOnlyKey, &provision_only);
    if (err == ESP_OK && provision_only != 0) {
        nvs_close(handle);
        return kProvisionOnlyCredentials;
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return err;
    }

    size_t actual_ssid_size = ssid_size;
    size_t actual_password_size = password_size;
    err = nvs_get_str(handle, net_cfg::kWifiCfgSsidKey, ssid, &actual_ssid_size);
    if (err == ESP_OK) {
        err = nvs_get_str(handle, net_cfg::kWifiCfgPasswordKey, password, &actual_password_size);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            password[0] = '\0';
            err = ESP_OK;
        }
    }

    nvs_close(handle);
    return err;
}

esp_err_t wifi_load_sta_credentials_or_default(char *ssid, size_t ssid_size,
                                               char *password, size_t password_size) {
    if (ssid == NULL || ssid_size == 0 || password == NULL || password_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    ssid[0] = '\0';
    password[0] = '\0';
    const esp_err_t err = load_saved_sta_credentials(ssid, ssid_size, password, password_size);
    if (err == ESP_OK || err == kProvisionOnlyCredentials) {
        return err;
    }

    strncpy(ssid, net_cfg::kDefaultStaSsid, ssid_size - 1);
    ssid[ssid_size - 1] = '\0';
    strncpy(password, net_cfg::kDefaultStaPassword, password_size - 1);
    password[password_size - 1] = '\0';
    return ESP_OK;
}

static void fill_sta_config(wifi_config_t *wifi_config, const char *ssid, const char *password) {
    memset(wifi_config, 0, sizeof(*wifi_config));
    strncpy(reinterpret_cast<char *>(wifi_config->sta.ssid), ssid, sizeof(wifi_config->sta.ssid) - 1);
    strncpy(reinterpret_cast<char *>(wifi_config->sta.password), password, sizeof(wifi_config->sta.password) - 1);
    wifi_config->sta.threshold.authmode =
        (password[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
}

void wifi_get_default_runtime_config(WifiRuntimeConfig *config) {
    if (config == NULL) {
        return;
    }

    config->comm_mode = WifiCommMode::kMicroRosUart;
    strncpy(config->microros_agent_ip, net_cfg::kDefaultMicroRosAgentIp,
            sizeof(config->microros_agent_ip) - 1);
    config->microros_agent_ip[sizeof(config->microros_agent_ip) - 1] = '\0';
    config->microros_agent_port = net_cfg::kDefaultMicroRosAgentPort;
    config->microros_uart_baud_rate = net_cfg::kMicroRosUartBaudRate;
}

static bool is_valid_runtime_config(const WifiRuntimeConfig *config) {
    if (config == NULL || config->microros_agent_ip[0] == '\0' ||
        config->microros_agent_port == 0 ||
        !net_cfg::is_valid_microros_uart_baud_rate(config->microros_uart_baud_rate)) {
        return false;
    }

    return SystemGlobals::IsWifiCommModeValid(config->comm_mode);
}

static void ensure_wifi_stack_ready() {
    static bool s_netif_initialized = false;
    static bool s_event_loop_initialized = false;

    if (!s_netif_initialized) {
        esp_err_t err = esp_netif_init();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_ERROR_CHECK(err);
        }
        s_netif_initialized = true;
    }

    if (!s_event_loop_initialized) {
        esp_err_t err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_ERROR_CHECK(err);
        }
        s_event_loop_initialized = true;
    }

    if (!s_wifi_driver_initialized) {
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&cfg));
        s_wifi_driver_initialized = true;
    }

    if (s_wifi_event_group == nullptr) {
        s_wifi_event_group = xEventGroupCreate();
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        if (s_sta_auto_connect_enabled) {
            esp_wifi_connect();
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        clear_connected_sta_credentials();
        if (s_sta_auto_connect_enabled) {
            ESP_LOGW(TAG, "STA disconnected, retrying...");
            esp_wifi_connect();
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = static_cast<ip_event_got_ip_t *>(event_data);
        ESP_LOGI(TAG, "STA connected, got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        mark_sta_connected_credentials();
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

void wifi_init_softap(void) {
    ensure_wifi_stack_ready();
    s_sta_auto_connect_enabled = false;

    if (s_ap_netif == nullptr) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
    }

    wifi_config_t wifi_config = {};
    strncpy(reinterpret_cast<char *>(wifi_config.ap.ssid), system_globals().runtime.device_name,
            sizeof(wifi_config.ap.ssid) - 1);
    wifi_config.ap.ssid_len = strlen(system_globals().runtime.device_name);
    wifi_config.ap.password[0] = 0;
    wifi_config.ap.authmode = WIFI_AUTH_OPEN;
    wifi_config.ap.max_connection = 4;
    wifi_config.ap.channel = 1;

    esp_wifi_stop();
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    ESP_LOGW(TAG, "Provisioning AP started, SSID: %s", wifi_config.ap.ssid);
}

bool wifi_init_sta(void) {
    ensure_wifi_stack_ready();
    s_sta_auto_connect_enabled = true;

    if (s_sta_netif == nullptr) {
        s_sta_netif = esp_netif_create_default_wifi_sta();
    }

    if (!s_event_handlers_registered) {
        ESP_ERROR_CHECK(esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
        ESP_ERROR_CHECK(esp_event_handler_instance_register(
            IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));
        s_event_handlers_registered = true;
    }

    char ssid[33] = {0};
    char password[65] = {0};
    esp_err_t creds_err = load_saved_sta_credentials(ssid, sizeof(ssid), password, sizeof(password));
    if (creds_err == ESP_OK) {
        ESP_LOGI(TAG, "Using saved STA credentials for SSID: %s", ssid);
    } else if (creds_err == kProvisionOnlyCredentials) {
        ESP_LOGW(TAG, "Wi-Fi provisioning mode requested; skipping saved/default STA credentials.");
        return false;
    } else {
        strncpy(ssid, net_cfg::kDefaultStaSsid, sizeof(ssid) - 1);
        strncpy(password, net_cfg::kDefaultStaPassword, sizeof(password) - 1);
        ESP_LOGW(TAG, "Saved STA credentials not found, trying default SSID: %s", ssid);
    }

    wifi_config_t wifi_config = {};
    fill_sta_config(&wifi_config, ssid, password);
    cache_pending_sta_credentials(ssid, password);

    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    clear_connected_sta_credentials();
    esp_wifi_stop();
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    ESP_LOGI(TAG, "Waiting for STA connection...");
    const EventBits_t bits = xEventGroupWaitBits(
        s_wifi_event_group,
        WIFI_CONNECTED_BIT,
        pdFALSE,
        pdFALSE,
        pdMS_TO_TICKS(net_cfg::kWifiConnectTimeoutMs));

    if ((bits & WIFI_CONNECTED_BIT) != 0) {
        ESP_LOGI(TAG, "STA connection established.");
        return true;
    }

    ESP_LOGW(TAG, "STA connect timeout after %lu ms.",
             static_cast<unsigned long>(net_cfg::kWifiConnectTimeoutMs));
    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_stop());
    return false;
}

void wifi_init_espnow() {
    ensure_wifi_stack_ready();

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));
}

esp_err_t wifi_save_sta_credentials(const char *ssid, const char *password) {
    if (ssid == NULL || ssid[0] == '\0' || password == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(net_cfg::kWifiCfgNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_set_str(handle, net_cfg::kWifiCfgSsidKey, ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(handle, net_cfg::kWifiCfgPasswordKey, password);
    }
    if (err == ESP_OK) {
        err = nvs_erase_key(handle, net_cfg::kWifiCfgProvisionOnlyKey);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);
    return err;
}

esp_err_t wifi_clear_sta_credentials(void) {
    s_sta_auto_connect_enabled = false;
    clear_connected_sta_credentials();
    cache_pending_sta_credentials("", "");

    nvs_handle_t handle;
    esp_err_t err = nvs_open(net_cfg::kWifiCfgNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    esp_err_t op_err = nvs_erase_key(handle, net_cfg::kWifiCfgSsidKey);
    if (op_err != ESP_OK && op_err != ESP_ERR_NVS_NOT_FOUND) {
        err = op_err;
    }

    op_err = nvs_erase_key(handle, net_cfg::kWifiCfgPasswordKey);
    if (op_err != ESP_OK && op_err != ESP_ERR_NVS_NOT_FOUND) {
        err = op_err;
    }

    if (err == ESP_OK) {
        err = nvs_set_u8(handle, net_cfg::kWifiCfgProvisionOnlyKey, 1);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);

    const esp_err_t restore_err = esp_wifi_restore();
    if (restore_err != ESP_OK && restore_err != ESP_ERR_WIFI_NOT_INIT) {
        return restore_err;
    }

    if (restore_err == ESP_OK) {
        esp_wifi_disconnect();
    }
    return err;
}

bool wifi_get_connected_sta_credentials(char *ssid, size_t ssid_size,
                                        char *password, size_t password_size) {
    if (ssid == NULL || ssid_size == 0 || password == NULL || password_size == 0) {
        return false;
    }

    portENTER_CRITICAL(&s_sta_credentials_lock);
    const bool connected = s_sta_connected;
    if (connected) {
        snprintf(ssid, ssid_size, "%s", s_connected_sta_ssid);
        snprintf(password, password_size, "%s", s_connected_sta_password);
    }
    portEXIT_CRITICAL(&s_sta_credentials_lock);

    if (!connected) {
        ssid[0] = '\0';
        password[0] = '\0';
    }
    return connected;
}

esp_err_t wifi_load_runtime_config(WifiRuntimeConfig *config) {
    if (config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_get_default_runtime_config(config);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(net_cfg::kRuntimeCfgNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t comm_mode = static_cast<uint8_t>(config->comm_mode);
    esp_err_t read_err = nvs_get_u8(handle, net_cfg::kRuntimeCfgCommModeKey, &comm_mode);
    if (read_err == ESP_OK) {
        const WifiCommMode saved_mode = static_cast<WifiCommMode>(comm_mode);
        if (SystemGlobals::IsWifiCommModeValid(saved_mode)) {
            config->comm_mode = saved_mode;
        }
    } else if (read_err != ESP_ERR_NVS_NOT_FOUND) {
        err = read_err;
    }

    size_t ip_len = sizeof(config->microros_agent_ip);
    read_err = nvs_get_str(handle, net_cfg::kRuntimeCfgMicroRosAgentIpKey,
                           config->microros_agent_ip, &ip_len);
    if (read_err != ESP_OK && read_err != ESP_ERR_NVS_NOT_FOUND) {
        err = read_err;
    }

    uint16_t port = config->microros_agent_port;
    read_err = nvs_get_u16(handle, net_cfg::kRuntimeCfgMicroRosAgentPortKey, &port);
    if (read_err == ESP_OK) {
        config->microros_agent_port = port;
    } else if (read_err != ESP_ERR_NVS_NOT_FOUND) {
        err = read_err;
    }

    uint32_t baud_rate = config->microros_uart_baud_rate;
    read_err = nvs_get_u32(handle, net_cfg::kRuntimeCfgMicroRosUartBaudRateKey, &baud_rate);
    if (read_err == ESP_OK) {
        if (net_cfg::is_valid_microros_uart_baud_rate(baud_rate)) {
            config->microros_uart_baud_rate = baud_rate;
        } else {
            ESP_LOGW(TAG, "Invalid saved micro-ROS UART baud rate; using default");
        }
    } else if (read_err != ESP_ERR_NVS_NOT_FOUND) {
        err = read_err;
    }

    nvs_close(handle);

    if (!is_valid_runtime_config(config)) {
        wifi_get_default_runtime_config(config);
        return ESP_ERR_INVALID_ARG;
    }
    return err;
}

esp_err_t wifi_save_runtime_config(const WifiRuntimeConfig *config) {
    if (!is_valid_runtime_config(config)) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(net_cfg::kRuntimeCfgNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_set_u8(handle, net_cfg::kRuntimeCfgCommModeKey,
                     static_cast<uint8_t>(config->comm_mode));
    if (err == ESP_OK) {
        err = nvs_set_str(handle, net_cfg::kRuntimeCfgMicroRosAgentIpKey,
                          config->microros_agent_ip);
    }
    if (err == ESP_OK) {
        err = nvs_set_u16(handle, net_cfg::kRuntimeCfgMicroRosAgentPortKey,
                          config->microros_agent_port);
    }
    if (err == ESP_OK) {
        err = nvs_set_u32(handle, net_cfg::kRuntimeCfgMicroRosUartBaudRateKey,
                          config->microros_uart_baud_rate);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);
    return err;
}

esp_err_t wifi_save_comm_mode(WifiCommMode mode) {
    WifiRuntimeConfig config = {};
    (void)wifi_load_runtime_config(&config);
    config.comm_mode = mode;
    return wifi_save_runtime_config(&config);
}

esp_err_t wifi_get_softap_ip_info(esp_netif_ip_info_t *ip_info) {
    if (ip_info == NULL || s_ap_netif == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_netif_get_ip_info(s_ap_netif, ip_info);
}
