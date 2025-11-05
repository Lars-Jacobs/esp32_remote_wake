#include <stdio.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "mqtt_client.h"
#include "driver/gpio.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "credentials.h"

#define LED_GPIO_PIN 38

// --- This file will be embedded by the CMakeLists.txt build step ---
extern const uint8_t hivemq_ca_cert_pem_start[] asm("_binary_hivemq_ca_cert_pem_start");
extern const uint8_t hivemq_ca_cert_pem_end[]   asm("_binary_hivemq_ca_cert_pem_end");

// --- Global client handle ---
static esp_mqtt_client_handle_t mqtt_client = NULL;

// Forward declarations
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data);
static void send_magic_packet(void);
static void turn_on_led(void);
static void turn_off_led(void);
static void udp_send(uint8_t *data, size_t len);
static void time_sync_notification_cb(struct timeval *tv); // <-- NEW SNTP callback

void app_main(void)
{
    // Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Initialize networking
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    // Register Wi-Fi event handlers
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    // Initialize Wi-Fi
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    
    // Set Wi-Fi credentials
    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASSWORD,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_config(ESP_IF_WIFI_STA, &wifi_config));
    
    // Start Wi-Fi
    ESP_ERROR_CHECK(esp_wifi_start());
    printf("Wi-Fi initialization complete. Waiting for connection...\n");

    // Configure LED GPIO
    gpio_reset_pin(LED_GPIO_PIN);
    gpio_set_direction(LED_GPIO_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_GPIO_PIN, 0); // Start with LED off
    
    // app_main exits here; all logic is now in event handlers.
}

// --- NEW SNTP Callback Function ---
static void time_sync_notification_cb(struct timeval *tv)
{
    printf("NTP time synchronized: %s", ctime(&tv->tv_sec));
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        printf("Wi-Fi started, connecting...\n");
        esp_wifi_connect();
    
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        printf("Wi-Fi disconnected, retrying...\n");
        
        // Stop MQTT client if Wi-Fi is lost
        if (mqtt_client) {
            esp_sntp_stop(); // Stop SNTP
            esp_mqtt_client_stop(mqtt_client);
        }
        esp_wifi_connect(); // Attempt to reconnect to Wi-Fi
    
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        printf("Got IP address: " IPSTR "\n", IP2STR(&event->ip_info.ip));

        // --- NEW: Initialize and wait for SNTP time sync ---
        printf("Initializing SNTP...\n");
        // Set timezone to Central European Time (Leuven)
        setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1); 
        tzset();
        esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, "pool.ntp.org");
        esp_sntp_set_time_sync_notification_cb(time_sync_notification_cb);
        esp_sntp_init();

        // Wait for time to be set
        int retry = 0;
        const int retry_count = 15;
        while (sntp_get_sync_status() == SNTP_SYNC_STATUS_RESET && ++retry < retry_count) {
            printf("Waiting for system time to be set... (%d/%d)\n", retry, retry_count);
            vTaskDelay(2000 / portTICK_PERIOD_MS);
        }

        if (retry == retry_count) {
            printf("Failed to sync NTP time. MQTT will likely fail.\n");
        } else {
            printf("System time is set.\n");
        }
        // --- END OF NEW SNTP CODE ---

        // --- Start MQTT client *after* NTP sync ---
        if (mqtt_client == NULL) {
            printf("Initializing MQTT client...\n");

            const esp_mqtt_client_config_t mqtt_cfg = {
                .broker.address.uri = MQTT_BROKER_URI,
                
                // Provide the broker's root CA certificate
                .broker.verification.certificate = (const char *)hivemq_ca_cert_pem_start,
                
                // Corrected credentials struct
                .credentials = {
                    .username = MQTT_USERNAME,
                    .authentication.password = MQTT_PASSWORD,
                },
            };
            
            mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
            esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
        }
        
        printf("Starting MQTT client...\n");
        esp_mqtt_client_start(mqtt_client);
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;
    esp_mqtt_client_handle_t client = event->client;
    
    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            printf("MQTT connected to broker\n");
            // Subscribe to topics after connection
            esp_mqtt_client_subscribe(client, MQTT_TOPIC_PC_WAKE, 1);
            printf("Subscribed to topic: %s\n", MQTT_TOPIC_PC_WAKE);
            esp_mqtt_client_subscribe(client, MQTT_TOPIC_MCU_LED, 1);
            printf("Subscribed to topic: %s\n", MQTT_TOPIC_MCU_LED);
            break;
            
        case MQTT_EVENT_DISCONNECTED:
            printf("MQTT disconnected from broker\n");
            break;
        
        case MQTT_EVENT_SUBSCRIBED:
            printf("MQTT_EVENT_SUBSCRIBED, msg_id=%d\n", event->msg_id);
            break;
        case MQTT_EVENT_UNSUBSCRIBED:
            printf("MQTT_EVENT_UNSUBSCRIBED, msg_id=%d\n", event->msg_id);
            break;
        case MQTT_EVENT_PUBLISHED:
            printf("MQTT_EVENT_PUBLISHED, msg_id=%d\n", event->msg_id);
            break;
            
        case MQTT_EVENT_ERROR:
            printf("MQTT error occurred\n");
            if (event->error_handle) {
                // Print the error details
                printf("  Error code: 0x%x, esp_tls_last_esp_err: 0x%x, esp_tls_stack_err: 0x%x, esp_transport_sock_errno: 0x%x\n", 
                    event->error_handle->error_type, 
                    event->error_handle->esp_tls_last_esp_err,
                    event->error_handle->esp_tls_stack_err,
                    event->error_handle->esp_transport_sock_errno);
            }
            break;
            
        case MQTT_EVENT_DATA:
            printf("Received message on topic: %.*s\r\n", event->topic_len, event->topic);
            printf("Message data: %.*s\r\n", event->data_len, event->data);
            
            if (strncmp(event->topic, MQTT_TOPIC_PC_WAKE, event->topic_len) == 0) {
                printf("Wake command received!\n");
                send_magic_packet();
            } else if (strncmp(event->topic, MQTT_TOPIC_MCU_LED, event->topic_len) == 0) {
                printf("LED command received!\n");
                if (strncmp(event->data, "ON", event->data_len) == 0) {
                    turn_on_led();
                } else if (strncmp(event->data, "OFF", event->data_len) == 0) {
                    turn_off_led();
                }
            }
            break;
            
        default:
            printf("Other MQTT event: %d\n", event->event_id);
            break;
    }
}

static void send_magic_packet()
{
    printf("Sending magic packet to wake up the PC...\n");
    
    // Define packet
    uint8_t packet[102];
    uint8_t mac_address[6] = { 
        TARGET_MAC_BYTE_0, TARGET_MAC_BYTE_1, TARGET_MAC_BYTE_2,
        TARGET_MAC_BYTE_3, TARGET_MAC_BYTE_4, TARGET_MAC_BYTE_5
    };
    
    // 6 bytes of 0xFF
    memset(packet, 0xFF, 6); 
    
    // 16 repetitions of the MAC address
    for (int i = 1; i <= 16; i++) {
        memcpy(packet + i * 6, mac_address, 6);
    }

    // Send packet
    udp_send(packet, sizeof(packet));
}

static void turn_on_led(void)
{
    printf("Turning on the MCU LED...\n");
    gpio_set_level(LED_GPIO_PIN, 1);
}

static void turn_off_led(void)
{
    printf("Turning off the MCU LED...\n");
    gpio_set_level(LED_GPIO_PIN, 0);
}

static void udp_send(uint8_t *data, size_t len)
{
    // Create UDP socket
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        printf("Failed to create socket (Error %d)\n", errno);
        return;
    }

    // Enable broadcast
    int broadcast = 1;
    if (setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast)) < 0) {
        printf("Failed to set socket options (Error %d)\n", errno);
        close(sock);
        return;
    }

    // Configure destination address (broadcast to port 9)
    struct sockaddr_in dest_addr;
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(9); // WOL uses port 9
    dest_addr.sin_addr.s_addr = htonl(INADDR_BROADCAST); // Global broadcast

    // Send the packet
    int sent = sendto(sock, data, len, 0, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
    if (sent < 0) {
        printf("Failed to send UDP packet (Error %d)\n", errno);
    } else {
        printf("Magic packet sent successfully (%d bytes)\n", sent);
    }

    // Close socket
    close(sock);
}