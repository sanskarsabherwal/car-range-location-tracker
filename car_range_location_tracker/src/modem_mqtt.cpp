// modem_mqtt.cpp: connects over LTE-M and talks to Azure IoT Hub with MQTT over TLS.

#include <Arduino.h>
#include <time.h>
#include <sys/time.h>
#include "pins.h"
#include "modem_mqtt.h"
#include "error_log.h"
#include "gps.h"
#include "messages.h"
#include "storage.h"
#include "config.h"
#include "secrets.h"

#include <StreamDebugger.h>
#include <SSLClient.h>
#include <PubSubClient.h>

// Network settings, found by trial on Nov 30
#define NETWORK_APN "iot.truphone.com"   // 1GLOBAL's default APN
#define NETWORK_MODE_LTE_ONLY 38         // AT+CNMP=38 (AT manual p. 95)
#define PREFERRED_MODE_CAT_M 1           // AT+CMNB=1 (AT manual p. 96)
// Data connection tries and gap, same as LilyGO's Azure example
#define DATA_CONNECT_TRIES 3
#define DATA_RETRY_DELAY_MS 3000
// ms to let the modem finish turning off (takes up to 6.9 s per the SIM7000 hardware guide)
#define MODEM_OFF_WAIT_MS 8000
// Failed logins in a row before rejoining the network. A second login usually worked (Dec 3).
#define LOGINS_BEFORE_REJOIN 3

// Azure IoT Hub MQTT settings, same as simulator/simulator.py
#define IOTHUB_HOST "car-range-tracking-cloud.azure-devices.net"
#define IOTHUB_PORT 8883
#define IOTHUB_API_VERSION "2021-04-12"
// Bytes. The SAS token login doesn't fit PubSubClient's default 256.
#define MQTT_BUFFER_SIZE 512
// IoT Hub delivers cloud messages at QoS 1 at most (Microsoft's IoT Hub MQTT docs)
#define CLOUD_SUBSCRIBE_QOS 1
// Seconds between MQTT pings. The default 15 s is too short on cellular; matches the simulator.
#define MQTT_KEEPALIVE_S 60

// Clock (E16) comes from a web reply's Date header, which is always UTC. The modem's own clock
// was 6 hours off (Dec 3). This page sends headers only.
#define TIME_HOST "connectivitycheck.gstatic.com"
#define TIME_PATH "/generate_204"
#define TIME_PORT 80
// Modem socket for the time request (Azure uses 0)
#define TIME_SOCKET 1
// Seconds to connect, and ms to wait for the reply
#define TIME_CONNECT_TIMEOUT_S 20
#define TIME_REPLY_TIMEOUT_MS 10000
// Characters; longer reply lines get cut
#define TIME_LINE_MAX 80

// IoT Hub's root certificate, DigiCert Global Root G2 (from cacerts.digicert.com).
// It's public, not a secret.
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

// Bytes of recent modem traffic kept for the error log
#define TRAFFIC_BUFFER_SIZE 4096

// Keeps recent modem traffic so a failure can be logged with what the modem said. It's a
// Stream because StreamDebugger copies traffic into one.
class TrafficBuffer : public Stream {
  public:
    size_t write(uint8_t c) override {
        if (c == '\r') {
            return 1;
        }
        // Encrypted bytes aren't readable, so show them as dots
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
// devices/<id>/messages/devicebound/#. The # also covers the properties IoT Hub adds.
static String cloudTopic;

// Saved so we can log back in if the connection drops
static String mqttDeviceId;
static String mqttUsername;

// No point trying Azure without a data connection
static bool dataConnected = false;
static int failedLogins = 0;

// Estimated data use this UTC month (E13). commsTask only, except capReached.
static int usageMonth = -1;         // UTC year x 12 + month; -1 until known
static uint32_t usageBytes = 0;
static uint32_t unsavedBytes = 0;   // counted since the last save to flash
static bool usageLoaded = false;
static volatile bool capReached = false;

// Names the failure if the modem traffic shows it, otherwise "unknown"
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

    // Anything after our own close is cleanup, not the cause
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

// Logs a failure along with the recent modem traffic. extra goes at the start of the detail.
static void logFailure(const char* what, ErrorCode code, const String& extra = "") {
    // Copy first, since asking for the signal adds more traffic
    String log = traffic.text();
    const char* reason = findReason(log);
    String detail = extra + "signal " + String(modem.getSignalQuality()) + ", modem traffic:\n" +
                    log;
    logError("modem_mqtt", what, code, reason, detail);
    traffic.clear();
}

// UTC year x 12 + month now, or -1 if the clock isn't set
static int monthNow() {
    time_t now = time(nullptr);
    if (now < (time_t)MIN_VALID_UTC) {
        return -1;
    }
    struct tm utc;
    gmtime_r(&now, &utc);
    return (utc.tm_year + 1900) * 12 + utc.tm_mon;
}

// Saves the data counter to flash if anything was counted since the last save
static void saveUsage() {
    if (usageMonth < 0 || unsavedBytes == 0) {
        return;
    }
    if (usageSave(usageMonth, usageBytes)) {
        unsavedBytes = 0;
    } else {
        logError("modem_mqtt", "data use not saved", ERR_USAGE_SAVE, "flash write failed", "");
    }
}

// Adds bytes sent to this month's total and updates the cap (E13)
static void countData(uint32_t bytes) {
    if (!usageLoaded) {
        usageLoaded = true;
        int savedMonth = -1;
        uint32_t savedBytes = 0;
        if (usageLoad(savedMonth, savedBytes)) {
            usageMonth = savedMonth;
            usageBytes = savedBytes;
        }
    }
    int month = monthNow();
    if (month >= 0 && month != usageMonth) {
        // A new month starts from 0. Bytes counted before the clock was set stay in it.
        if (usageMonth >= 0) {
            usageBytes = 0;
        }
        usageMonth = month;
    }
    usageBytes += bytes;
    unsavedBytes += bytes;
    bool reached = usageBytes >= DATA_CAP_BYTES;
    if (reached && !capReached) {
        Serial.println("Monthly data cap reached: tel stops until next month (E13)");
    }
    capReached = reached;
    if (unsavedBytes >= DATA_SAVE_EVERY_BYTES) {
        saveUsage();
    }
}

bool modemDataCapReached() {
    return capReached;
}

// Sends "AT" up to 10 times. True if the modem says OK (same as LilyGO's ATdebug example).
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

    // Hold the power key 1 s, then give it 3 s to boot (timings from LilyGO's ATdebug example)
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

// Turns the modem off (TinyGSM sends AT+CPOWD=1). Logged if it doesn't confirm.
static void turnModemOff() {
    if (!modem.poweroff()) {
        logError("modem_mqtt", "modem did not confirm power off", ERR_MODEM_POWER_OFF, "unknown",
                 "");
    }
}

// Powers the modem off and on and turns GPS back on. Like unplugging it, which fixed a stuck
// modem on Dec 3.
static void modemPowerCycle() {
    Serial.println("Restarting modem...");
    turnModemOff();
    delay(MODEM_OFF_WAIT_MS);
    modemPowerOn();
    gpsOn();
}

// Picks LTE-M on AT&T and waits for the network. False if it couldn't join.
static bool tryRegister() {
    modem.setNetworkMode(NETWORK_MODE_LTE_ONLY);
    modem.setPreferredMode(PREFERRED_MODE_CAT_M);

    // Mode 4: try this carrier, fall back to automatic (AT manual p. 47)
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
    // Shows which carrier we actually joined
    Serial.print("Registered on network: ");
    Serial.println(modem.getOperator());
    return true;
}

void modemConnectNetwork() {
    if (!tryRegister()) {
        // Retrying a stuck modem doesn't help, so restart it first
        modemPowerCycle();
        if (!tryRegister()) {
            return;
        }
    }

    // One failed try is normal on cellular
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

// Reads the reply up to its Date line and returns it in lower case, or "" if none came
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

// Turns "date: fri, 04 dec 2026 00:24:27 gmt" into UTC Unix seconds, or 0 if it can't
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
    // mktime() uses local time, so set local time to UTC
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

// Logs in to Azure with the saved device ID and username. True if connected.
static bool mqttLogin() {
    if (!dataConnected) {
        Serial.println("No data connection, not connecting to Azure");
        return false;
    }
    Serial.println("Connecting to Azure IoT Hub...");
    if (mqtt.connect(mqttDeviceId.c_str(), mqttUsername.c_str(), SAS_TOKEN)) {
        Serial.println("Connected to Azure IoT Hub");
        failedLogins = 0;
        countData(DATA_BYTES_PER_LOGIN);
        // Each login starts a clean session, so subscribe every time
        if (!mqtt.subscribe(cloudTopic.c_str(), CLOUD_SUBSCRIBE_QOS)) {
            logError("modem_mqtt", "subscribe to cloud messages failed", ERR_MQTT_SUBSCRIBE,
                     "unknown", "MQTT state " + String(mqtt.state()));
        }
        return true;
    }
    failedLogins++;
    // state() codes are in PubSubClient.h
    logFailure("MQTT connect failed", ERR_MQTT_CONNECT,
               "MQTT state " + String(mqtt.state()) + ", ");
    return false;
}

// Passes a cloud message to the handler. Runs inside mqtt.loop(), in commsTask.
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
    // Always check Azure's certificate, never setInsecure()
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
    // Reads Azure's replies, including pings, as soon as they come in
    mqtt.loop();
}

int modemSignalQuality() {
    return modem.getSignalQuality();
}

void modemRestart() {
    // Close the old TLS connection while the modem can still answer, or the next login thinks
    // it's still connected
    tls.stop();
    modemPowerCycle();
    dataConnected = false;
    failedLogins = 0;
    modemConnectNetwork();
    mqttLogin();
}

void modemPowerOff() {
    // RAM is lost in deep sleep, so keep the data count (E13)
    saveUsage();
    // Same as modemRestart(): close TLS while the modem can still answer
    tls.stop();
    turnModemOff();
    dataConnected = false;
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
        countData(DATA_BYTES_PER_MESSAGE);
        // Only keep traffic since the last good send
        traffic.clear();
        return true;
    }
    logFailure("publish failed", ERR_MQTT_PUBLISH, "MQTT state " + String(mqtt.state()) + ", ");
    return false;
}
