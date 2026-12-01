// modem_mqtt.cpp: connects to LTE-M and sends/receives MQTT messages with Azure IoT Hub over TLS.

#include <Arduino.h>
#include "pins.h"
#include "modem_mqtt.h"
#include "secrets.h"

// Plain SIM7000 driver, not the SSL one: the modem's own TLS is broken on firmware 1529B08,
// so the ESP32 does TLS itself (see docs/project-plan.md, "Decision (Nov 30)").
#define TINY_GSM_MODEM_SIM7000
// 1024-byte receive buffer, same as SSLClient's TinyGSM example
#define TINY_GSM_RX_BUFFER 1024
#include <TinyGsmClient.h>
#include <SSLClient.h>
#include <PubSubClient.h>

// Network settings found by hand on Nov 30
#define NETWORK_APN "iot.truphone.com"   // 1GLOBAL default APN
#define NETWORK_MODE_LTE_ONLY 38         // AT+CNMP=38 (AT manual p. 95)
#define PREFERRED_MODE_CAT_M 1           // AT+CMNB=1 (AT manual p. 96)
// Data connection retries, same as LilyGO's MqttsBuiltlnAzureIOTHub example (3 tries, 3 s apart)
#define DATA_CONNECT_TRIES 3
#define DATA_RETRY_DELAY_MS 3000

// Azure IoT Hub MQTT settings, same as simulator/simulator.py
#define IOTHUB_HOST "car-range-tracking-cloud.azure-devices.net"
#define IOTHUB_PORT 8883
#define IOTHUB_API_VERSION "2021-04-12"
// The SAS token login is longer than PubSubClient's default 256-byte packet
#define MQTT_BUFFER_SIZE 512
// Seconds between MQTT pings. PubSubClient's default is 15 s, too short over cellular.
// 60 s matches KEEPALIVE_S in simulator/simulator.py.
#define MQTT_KEEPALIVE_S 60

// Azure IoT Hub root certificate: DigiCert Global Root G2.
// Copied from simulator/certs/DigiCertGlobalRootG2.pem (downloaded from cacerts.digicert.com).
// Public certificate, not a secret.
static const char AZURE_CA_CERT[] = R"(-----BEGIN CERTIFICATE-----
MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh
MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3
d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH
MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT
MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j
b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG
9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI
2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx
1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ
q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz
tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ
vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP
BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV
5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY
1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4
NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG
Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91
8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe
pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl
MrY=
-----END CERTIFICATE-----
)";

// Layers, same idea as the simulator (paho on top of TLS on top of the network):
// MQTT -> TLS on the ESP32 -> plain TCP through the modem -> modem
static TinyGsm modem(Serial1);
static TinyGsmClient tcp(modem);
static SSLClient tls(&tcp);
static PubSubClient mqtt(tls);

// Saved by modemConnectMQTT() so mqttPublish() can log in again if the connection drops
static String mqttDeviceId;
static String mqttUsername;

// Set by modemConnectNetwork(); no point trying Azure without a data connection
static bool dataConnected = false;

// Sends "AT" up to 10 times. Returns true if the modem replies "OK".
// Same as checkRespond() in LilyGO's ATdebug example.
static bool modemResponds() {
    for (int i = 0; i < 10; i++) {
        Serial1.print("AT\r\n");
        String reply = Serial1.readString();
        if (reply.indexOf("OK") >= 0) {
            return true;
        }
        delay(200);
    }
    return false;
}

void modemPowerOn() {
    // 115200 baud, same as LilyGO's ATdebug example
    Serial1.begin(115200, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);

    pinMode(MODEM_DTR_PIN, OUTPUT);
    digitalWrite(MODEM_DTR_PIN, LOW);

    pinMode(MODEM_PWRKEY_PIN, OUTPUT);

    if (modemResponds()) {
        Serial.println("Modem OK");
        return;
    }

    // Press the power key for 1000 ms, then wait 3000 ms for the modem to boot.
    // Timings from LilyGO's ATdebug example (MODEM_POWERON_PULSE_WIDTH_MS, MODEM_START_WAIT_MS).
    Serial.println("Turning modem on...");
    digitalWrite(MODEM_PWRKEY_PIN, LOW);
    delay(100);
    digitalWrite(MODEM_PWRKEY_PIN, HIGH);
    delay(1000);
    digitalWrite(MODEM_PWRKEY_PIN, LOW);
    delay(3000);

    if (modemResponds()) {
        Serial.println("Modem OK");
    } else {
        Serial.println("Modem not responding");
    }
}

void modemConnectNetwork() {
    modem.setNetworkMode(NETWORK_MODE_LTE_ONLY);
    modem.setPreferredMode(PREFERRED_MODE_CAT_M);

    // Mode 4 = try this operator, fall back to automatic if it fails (AT manual p. 47)
    modem.sendAT("+COPS=4,2,\"310410\"");
    modem.waitResponse(120000L);

    Serial.println("Waiting for network...");
    if (!modem.waitForNetwork(120000L)) {
        Serial.println("Network registration failed");
        Serial.print("Signal (same as AT+CSQ, 99 = none): ");
        Serial.println(modem.getSignalQuality());
        Serial.print("Registration (same as AT+CEREG, 2 = searching, 3 = denied): ");
        Serial.println((int)modem.getRegistrationStatus());
        return;
    }
    // Same as AT+COPS?, so we can see which carrier we actually joined
    Serial.print("Registered on network: ");
    Serial.println(modem.getOperator());

    // A single failed attempt is normal on cellular, so try a few times
    for (int attempt = 1; attempt <= DATA_CONNECT_TRIES; attempt++) {
        if (modem.gprsConnect(NETWORK_APN)) {
            dataConnected = true;
            Serial.print("Online, IP: ");
            Serial.println(modem.getLocalIP());
            return;
        }
        Serial.print("Data connection failed, attempt ");
        Serial.print(attempt);
        Serial.print(" of ");
        Serial.println(DATA_CONNECT_TRIES);
        delay(DATA_RETRY_DELAY_MS);
    }
    Serial.println("No data connection");
}

// Logs in to Azure with the saved device ID and username. Returns true if connected.
static bool mqttLogin() {
    if (!dataConnected) {
        Serial.println("No data connection, not connecting to Azure");
        return false;
    }
    Serial.println("Connecting to Azure IoT Hub...");
    if (mqtt.connect(mqttDeviceId.c_str(), mqttUsername.c_str(), SAS_TOKEN)) {
        Serial.println("Connected to Azure IoT Hub");
        return true;
    }
    // state() codes are listed in PubSubClient.h
    Serial.print("MQTT connect failed, state: ");
    Serial.println(mqtt.state());
    return false;
}

void modemConnectMQTT(const char* deviceId) {
    // The ESP32 checks Azure's certificate; never use setInsecure()
    tls.setCACert(AZURE_CA_CERT);

    mqtt.setServer(IOTHUB_HOST, IOTHUB_PORT);
    mqtt.setBufferSize(MQTT_BUFFER_SIZE);
    mqtt.setKeepAlive(MQTT_KEEPALIVE_S);

    mqttDeviceId = deviceId;
    mqttUsername = String(IOTHUB_HOST) + "/" + deviceId + "/?api-version=" + IOTHUB_API_VERSION;

    mqttLogin();
}

void mqttLoop() {
    // Reads Azure's replies (including ping replies) as soon as they arrive
    mqtt.loop();
}

void mqttPublish(const char* topic, const char* payload) {
    if (!mqtt.connected()) {
        Serial.print("MQTT disconnected, state: ");
        Serial.println(mqtt.state());
        if (!mqttLogin()) {
            return;
        }
    }

    if (mqtt.publish(topic, payload)) {
        Serial.print("Sent: ");
        Serial.println(payload);
    } else {
        Serial.print("Publish failed, state: ");
        Serial.println(mqtt.state());
    }
}
