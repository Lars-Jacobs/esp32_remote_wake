#ifndef CREDENTIALS_H
#define CREDENTIALS_H

// Wi-Fi credentials
#define WIFI_SSID "your_wifi_ssid"
#define WIFI_PASSWORD "your_wifi_password"

// MQTT broker settings
#define MQTT_BROKER_URI "mqtts://your_broker_address:8883"
#define MQTT_USERNAME "your_mqtt_username"
#define MQTT_PASSWORD "your_mqtt_password"

// MQTT topics
#define MQTT_TOPIC_PC_WAKE "pc/wake"
#define MQTT_TOPIC_MCU_LED "mcu/led"

// Wake-on-LAN target MAC address (format: 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF)
#define TARGET_MAC_BYTE_0 0x00
#define TARGET_MAC_BYTE_1 0x00
#define TARGET_MAC_BYTE_2 0x00
#define TARGET_MAC_BYTE_3 0x00
#define TARGET_MAC_BYTE_4 0x00
#define TARGET_MAC_BYTE_5 0x00

#endif // CREDENTIALS_H
