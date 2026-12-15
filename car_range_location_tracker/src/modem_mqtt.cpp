// modem_mqtt.cpp: connects to LTE-M and sends/receives MQTT messages with Azure IoT Hub over TLS.

#include <Arduino.h>
#include <time.h>
#include <sys/time.h>
#include "pins.h"
#include "modem_mqtt.h"
#include "error_log.h"
#include "gps.h"
#include "messages.h"
#include "secrets.h"

#include <StreamDebugger.h>
#include <SSLClient.h>
#include <PubSubClient.h>

// Network settings found by hand on Nov 30
#define NETWORK_APN "iot.truphone.com"   // 1GLOBAL default APN
#define NETWORK_MODE_LTE_ONLY 38         // AT+CNMP=38 (AT manual p. 95)
#define PREFERRED_MODE_CAT_M 1           // AT+CMNB=1 (AT manual p. 96)
// Data connection retries, same as LilyGO's MqttsBuiltlnAzureIOTHub example (3 tries, 3 s apart)
#define DATA_CONNECT_TRIES 3
#define DATA_RETRY_DELAY_MS 3000
// Milliseconds to let the modem finish turning off before turning it on again. Turning off
// takes up to 6.9 s (SIM7000 Hardware Design V1.05, Table 9).
#define MODEM_OFF_WAIT_MS 8000
// Failed Azure logins in a row before joining the cell network again (our choice). Not after
// the first one: on Dec 3 the second login usually worked without rejoining.
#define LOGINS_BEFORE_REJOIN 3

// Azure IoT Hub MQTT settings, same as simulator/simulator.py
#define IOTHUB_HOST "car-range-tracking-cloud.azure-devices.net"
#define IOTHUB_PORT 8883
#define IOTHUB_API_VERSION "2021-04-12"
// The SAS token login is longer than PubSubClient's default 256-byte packet
#define MQTT_BUFFER_SIZE 512
// QoS for cloud-to-device messages: IoT Hub delivers at most QoS 1 ("Communicate with an IoT
// hub using the MQTT protocol", learn.microsoft.com, "Receive cloud-to-device messages")
#define CLOUD_SUBSCRIBE_QOS 1
// Seconds between MQTT pings. PubSubClient's default is 15 s, too short over cellular.
// 60 s matches KEEPALIVE_S in simulator/simulator.py.
#define MQTT_KEEPALIVE_S 60

// Clock (E16): the Date line of a web reply, which is always UTC. Not the modem's clock: on Dec 3
// it gave local time with no timezone, 6 hours off. This page replies with headers only.
#define TIME_HOST "connectivitycheck.gstatic.com"
#define TIME_PATH "/generate_204"
#define TIME_PORT 80
// Modem socket for the time request. Azure uses socket 0.
#define TIME_SOCKET 1
// Seconds to wait for the connection, and milliseconds for the reply (our choice)
#define TIME_CONNECT_TIMEOUT_S 20
#define TIME_REPLY_TIMEOUT_MS 10000
// Characters. Longer reply lines than this are cut short (our choice).
#define TIME_LINE_MAX 80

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


// Bytes of recent modem traffic kept in memory for the error log 
#define TRAFFIC_BUFFER_SIZE 4096

// Keeps the last modem traffic so a failure can be saved with what the modem said.
// It is a Stream because StreamDebugger copies traffic into one.
class TrafficBuffer : public Stream {
  public:
    size_t write(uint8_t c) override {
        if (c == '\r') {
            return 1;
        }
        // Encrypted bytes are not readable text
        bool isText = (c >= 32 && c < 127) || c == '\n';
        data[next] = isText ? (char)c : '.';
        next = (next + 1) % TRAFFIC_BUFFER_SIZE;
        if (count < TRAFFIC_BUFFER_SIZE) {
            count++;
        }
        return 1;
    }
    using Print::write;

    int available() override {
        return 0;
    }

    int read() override {
        return -1;
    }

    int peek() override {
        return -1;
    }

    void clear() {
        next = 0;
        count = 0;
    }

    // Returns the traffic, oldest first
    String text() const {
        String out;
        out.reserve(count);
        size_t start = (next + TRAFFIC_BUFFER_SIZE - count) % TRAFFIC_BUFFER_SIZE;
        for (size_t i = 0; i < count; i++) {
            out += data[(start + i) % TRAFFIC_BUFFER_SIZE];
        }
        return out;
    }

  private:
    char data[TRAFFIC_BUFFER_SIZE];
    size_t next = 0;
    size_t count = 0;
};

static TrafficBuffer traffic;
static StreamDebugger debugger(Serial1, traffic);
TinyGsm modem(debugger);
static TinyGsmClient tcp(modem);
static TinyGsmClient timeTcp(modem, TIME_SOCKET);
static SSLClient tls(&tcp);
static PubSubClient mqtt(tls);
static CloudMessageHandler cloudHandler = nullptr;
// devices/<id>/messages/devicebound/# (same Microsoft doc); # also matches the property list
// IoT Hub appends to the topic
static String cloudTopic;

// Saved by modemConnectMQTT() so mqttPublish() can log in again if the connection drops
static String mqttDeviceId;
static String mqttUsername;

// Set by modemConnectNetwork(); no point trying Azure without a data connection
static bool dataConnected = false;
static int failedLogins = 0;

// Names the failure only when the traffic shows it; otherwise "unknown".
static const char* findReason(const String& log) {
    int send = log.lastIndexOf("+CIPSEND=");
    int start = log.lastIndexOf("+CIPSTART=");

    if (start > send) {
        String part = log.substring(start);
        if (part.indexOf("CONNECT FAIL") >= 0) {
            return "modem said CONNECT FAIL";
        }
        if (part.indexOf("CONNECT OK") < 0 && part.indexOf("ERROR") < 0) {
            return "no answer to open connection";
        }
        return "unknown";
    }
    if (send < 0) {
        return "unknown";
    }

    // Anything after our own CIPCLOSE is cleanup, not the cause
    int close = log.indexOf("+CIPCLOSE=", send);
    String part = (close >= 0) ? log.substring(send, close) : log.substring(send);
    if (part.indexOf(", CLOSED") >= 0) {
        return "connection closed by network or server";
    }
    if (part.indexOf("SEND FAIL") >= 0) {
        return "modem said SEND FAIL";
    }
    if (part.indexOf("ERROR") >= 0) {
        return "modem said ERROR to send";
    }
    if (part.indexOf('>') < 0) {
        return "modem not ready to send (no > in time)";
    }
    if (part.indexOf("DATA ACCEPT") < 0) {
        return "no DATA ACCEPT in time";
    }
    return "unknown";
}

// Saves a failure with the recent modem traffic. code: from status.h; extra: added to the
// start of the detail saved to flash (empty if none)
static void logFailure(const char* what, ErrorCode code, const String& extra = "") {
    // Copy first: asking for the signal adds more traffic
    String log = traffic.text();
    const char* reason = findReason(log);
    String detail = extra + "signal " + String(modem.getSignalQuality()) + ", modem traffic:\n" +
                    log;
    logError("modem_mqtt", what, code, reason, detail);
    traffic.clear();
}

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

// Powers the modem off and on again, then turns GPS back on. Closest to unplugging it, which is
// what cleared a stuck modem on Dec 3.
static void modemPowerCycle() {
    Serial.println("Restarting modem...");
    if (!modem.poweroff()) {
        logError("modem_mqtt", "modem did not confirm power off", ERR_MODEM_POWER_OFF, "unknown",
                 "");
    }
    delay(MODEM_OFF_WAIT_MS);
    modemPowerOn();
    gpsOn();
}

// Sets LTE-M and AT&T, then waits for the network. Returns false if it could not join.
static bool tryRegister() {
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
        logFailure("network registration failed", ERR_NET_REGISTER);
        return false;
    }
    // Same as AT+COPS?, so we can see which carrier we actually joined
    Serial.print("Registered on network: ");
    Serial.println(modem.getOperator());
    return true;
}

void modemConnectNetwork() {
    if (!tryRegister()) {
        // Retrying a stuck modem does not help (signal 99, registration 0), so restart it first
        modemPowerCycle();
        if (!tryRegister()) {
            return;
        }
    }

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
    logFailure("data connection failed", ERR_DATA_CONNECT);
}

// Reads the reply until its Date line. Returns that line in lower case, or "" if none came.
static String readDateLine() {
    String line;
    unsigned long startMs = millis();
    while (millis() - startMs < TIME_REPLY_TIMEOUT_MS) {
        if (!timeTcp.available()) {
            delay(10);
            continue;
        }
        char c = (char)timeTcp.read();
        if (c != '\n') {
            if (line.length() < TIME_LINE_MAX) {
                line += c;
            }
            continue;
        }
        line.toLowerCase();
        if (line.startsWith("date:")) {
            return line;
        }
        line = "";
    }
    return "";
}

// Turns "date: fri, 04 dec 2026 00:24:27 gmt" into UTC Unix seconds. Returns 0 if it is not that.
static time_t parseDateLine(const String& line) {
    static const char MONTHS[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    char month[4] = "";
    struct tm utc = {};
    int year = 0;
    int found = sscanf(line.c_str(), "date: %*3s, %d %3s %d %d:%d:%d", &utc.tm_mday, month, &year,
                       &utc.tm_hour, &utc.tm_min, &utc.tm_sec);
    const char* at = strstr(MONTHS, month);
    if (found != 6 || at == nullptr) {
        return 0;
    }
    utc.tm_mon = (at - MONTHS) / 3;
    utc.tm_year = year - 1900;
    // mktime() reads local time, so make local time UTC
    setenv("TZ", "UTC0", 1);
    tzset();
    return mktime(&utc);
}

bool modemSyncClock() {
    if (!dataConnected) {
        Serial.println("No data connection, clock not set yet");
        return false;
    }

    if (!timeTcp.connect(TIME_HOST, TIME_PORT, TIME_CONNECT_TIMEOUT_S)) {
        logFailure("time server connect failed", ERR_TIME_CONNECT);
        return false;
    }
    timeTcp.print("HEAD " TIME_PATH " HTTP/1.1\r\nHost: " TIME_HOST "\r\n\r\n");
    String line = readDateLine();
    timeTcp.stop();

    time_t utc = parseDateLine(line);
    if (utc < (time_t)MIN_VALID_UTC) {
        logFailure("no time in the reply", ERR_TIME_REPLY);
        return false;
    }

    struct timeval now = {utc, 0};
    settimeofday(&now, nullptr);
    Serial.print("Clock set (UTC Unix s): ");
    Serial.println((unsigned long)utc);
    return true;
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
        failedLogins = 0;
        // Logging in again starts a clean session, so subscribe after every login
        if (!mqtt.subscribe(cloudTopic.c_str(), CLOUD_SUBSCRIBE_QOS)) {
            logError("modem_mqtt", "subscribe to cloud messages failed", ERR_MQTT_SUBSCRIBE,
                     "unknown", "MQTT state " + String(mqtt.state()));
        }
        return true;
    }
    failedLogins++;
    // state() codes are listed in PubSubClient.h
    logFailure("MQTT connect failed", ERR_MQTT_CONNECT,
               "MQTT state " + String(mqtt.state()) + ", ");
    return false;
}

// Passes a message from the cloud on to the handler. Runs inside mqtt.loop(), in commsTask.
static void onMqttMessage(char* topic, uint8_t* payload, unsigned int length) {
    (void)topic;
    if (cloudHandler != nullptr) {
        cloudHandler((const char*)payload, length);
    }
}

void modemSetCloudHandler(CloudMessageHandler handler) {
    cloudHandler = handler;
}

void modemConnectMQTT(const char* deviceId) {
    // The ESP32 checks Azure's certificate; never use setInsecure()
    tls.setCACert(AZURE_CA_CERT);

    mqtt.setServer(IOTHUB_HOST, IOTHUB_PORT);
    mqtt.setBufferSize(MQTT_BUFFER_SIZE);
    mqtt.setKeepAlive(MQTT_KEEPALIVE_S);
    mqtt.setCallback(onMqttMessage);
    cloudTopic = String("devices/") + deviceId + "/messages/devicebound/#";

    mqttDeviceId = deviceId;
    mqttUsername = String(IOTHUB_HOST) + "/" + deviceId + "/?api-version=" + IOTHUB_API_VERSION;

    mqttLogin();
}

void mqttLoop() {
    // Reads Azure's replies (including ping replies) as soon as they arrive
    mqtt.loop();
}

int modemSignalQuality() {
    return modem.getSignalQuality();
}

void modemRestart() {
    // Close the old TLS connection while the modem can still answer, so the next login does
    // not think it is still connected
    tls.stop();
    modemPowerCycle();
    dataConnected = false;
    failedLogins = 0;
    modemConnectNetwork();
    mqttLogin();
}

bool mqttReconnect() {
    if (mqtt.connected()) {
        return true;
    }
    Serial.print("MQTT disconnected, state: ");
    Serial.println(mqtt.state());
    if (!dataConnected || failedLogins >= LOGINS_BEFORE_REJOIN) {
        Serial.println("Joining the cell network again");
        dataConnected = false;
        failedLogins = 0;
        modemConnectNetwork();
    }
    return mqttLogin();
}

bool mqttPublish(const char* topic, const char* payload) {
    if (!mqttReconnect()) {
        return false;
    }

    if (mqtt.publish(topic, payload)) {
        Serial.print("Sent: ");
        Serial.println(payload);
        // Keep only what happened since the last good send
        traffic.clear();
        return true;
    }
    logFailure("publish failed", ERR_MQTT_PUBLISH, "MQTT state " + String(mqtt.state()) + ", ");
    return false;
}
