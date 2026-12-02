// Copy this file to secrets.h (same folder) and fill it in.
// secrets.h is git-ignored, so your passwords never get committed.
// Without secrets.h the bridge builds with Wi-Fi off.
#pragma once

// Your Wi-Fi. The ESP8266 only supports 2.4 GHz networks.
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASS "your-wifi-password"

// Login for the web page. The page can open the door, so set a password.
// An empty WEB_PASS ("") turns the login off.
#define WEB_USER "admin"
#define WEB_PASS "change-me"

// Name on the network: http://smilo-bridge.local/
#define BRIDGE_HOSTNAME "smilo-bridge"

// Home Assistant (optional): MQTT broker, e.g. the Mosquitto add-on.
// Use the broker's IP address; the ESP8266 can't resolve ".local" names.
// Leave MQTT_HOST undefined (commented out) to build without MQTT.
// #define MQTT_HOST "192.168.1.10"
// #define MQTT_PORT 1883
// #define MQTT_USER "mqtt-user"
// #define MQTT_PASS "mqtt-password"
