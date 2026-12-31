#include "OTAManager.h"

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Update.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <mbedtls/md.h>

#define CURRENT_VERSION "1.0.1"
#define CURRENT_BUILD 2

static const char* VERSION_URL =
    "https://raw.githubusercontent.com/Mica-team/Echo-software/main/echo-update/version.json";

static const char* FIRMWARE_BASE_URL =
    "https://raw.githubusercontent.com/Mica-team/Echo-software/main/echo-update/";

static const unsigned long WIFI_RETRY_INTERVAL = 10000UL;
static const unsigned long OTA_CHECK_INTERVAL = 300000UL;

static unsigned long lastWiFiAttempt = 0;
static unsigned long lastOTACheck = 0;
static bool updateInProgress = false;
static bool updateFound = false;
static bool wifiRequested = false;
static bool wifiSessionActive = false;
static bool otaSession = false;
static bool otaCheckRequested = false;

static Preferences preferences;

extern String command;

static String wifiSSID;
static String wifiPassword;

static void loadWiFiCredentials()
{
    preferences.begin("echo-ota", true);
    wifiSSID = preferences.getString("ssid", "");
    wifiPassword = preferences.getString("pass", "");
    preferences.end();
}

static void saveWiFiCredentials(const String& ssid, const String& password)
{
    preferences.begin("echo-ota", false);
    preferences.putString("ssid", ssid);
    preferences.putString("pass", password);
    preferences.end();

    wifiSSID = ssid;
    wifiPassword = password;
}

static void handleBluetoothWiFiCommand()
{
    if (command.startsWith("WIFI_SSID="))
    {
        String ssid = command.substring(10);
        ssid.trim();

        if (ssid.length() > 0)
        {
            saveWiFiCredentials(ssid, wifiPassword);
            Serial.println("OTA: Wi-Fi SSID saved");
            WiFi.disconnect(true, true);
            lastWiFiAttempt = 0;
        }

        command = "";
    }
    else if (command.startsWith("WIFI_PASS="))
    {
        String password = command.substring(10);
        password.trim();

        saveWiFiCredentials(wifiSSID, password);
        Serial.println("OTA: Wi-Fi password saved");
        WiFi.disconnect(true, true);
        lastWiFiAttempt = 0;
        command = "";
    }
    else if (command == "WIFI_CONNECT")
    {
        wifiRequested = true;
        lastWiFiAttempt = 0;
        command = "";
    }
    else if (command == "WIFI_DISCONNECT")
    {
        wifiRequested = false;
        otaCheckRequested = false;
        wifiSessionActive = false;
        otaSession = false;
        WiFi.disconnect(true, true);
        Serial.println("OTA: Wi-Fi disconnected by app");
        command = "";
    }
    else if (command == "OTA_CHECK")
    {
        wifiRequested = true;
        otaSession = true;
        otaCheckRequested = true;
        lastWiFiAttempt = 0;
        lastOTACheck = millis() - OTA_CHECK_INTERVAL;
        command = "";
    }
    else if (command == "WIFI_CLEAR")
    {
        preferences.begin("echo-ota", false);
        preferences.clear();
        preferences.end();

        wifiSSID = "";
        wifiPassword = "";
        wifiRequested = false;
        otaCheckRequested = false;
        wifiSessionActive = false;
        otaSession = false;
        WiFi.disconnect(true, true);
        Serial.println("OTA: Wi-Fi credentials cleared");
        command = "";
    }
}

static void connectWiFi()
{
    if (!wifiRequested || wifiSSID.length() == 0)
        return;

    if (WiFi.status() == WL_CONNECTED)
    {
        wifiRequested = false;
        wifiSessionActive = true;
        return;
    }

    if (millis() - lastWiFiAttempt < WIFI_RETRY_INTERVAL)
        return;

    lastWiFiAttempt = millis();

    Serial.println("OTA: Connecting Wi-Fi...");
    WiFi.mode(WIFI_STA);
    WiFi.begin(wifiSSID.c_str(), wifiPassword.c_str());
}

static bool isNewerBuild(int latestBuild)
{
    return latestBuild > CURRENT_BUILD;
}

static bool downloadAndFlash(const String& firmwareFile, const String& expectedSHA)
{
    if (firmwareFile.length() == 0 || expectedSHA.length() != 64)
    {
        Serial.println("OTA: Invalid firmware metadata");
        return false;
    }

    String url = String(FIRMWARE_BASE_URL) + firmwareFile;

    HTTPClient http;
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    if (!http.begin(url))
    {
        Serial.println("OTA: HTTP begin failed");
        return false;
    }

    http.setTimeout(15000);
    int code = http.GET();

    if (code != HTTP_CODE_OK)
    {
        Serial.print("OTA: Firmware download failed: ");
        Serial.println(code);
        http.end();
        return false;
    }

    int contentLength = http.getSize();

    if (contentLength <= 0)
    {
        Serial.println("OTA: Invalid firmware size");
        http.end();
        return false;
    }

    if (!Update.begin((size_t)contentLength))
    {
        Serial.print("OTA: Not enough space: ");
        Serial.println(Update.errorString());
        http.end();
        return false;
    }

    WiFiClient* stream = http.getStreamPtr();
    uint8_t buffer[1024];
    size_t written = 0;

    // Generic Mbed TLS digest API supports incremental SHA-256 hashing.
    mbedtls_md_context_t sha;
    mbedtls_md_init(&sha);

    const mbedtls_md_info_t* shaInfo = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (shaInfo == nullptr ||
        mbedtls_md_setup(&sha, shaInfo, 0) != 0 ||
        mbedtls_md_starts(&sha) != 0)
    {
        Serial.println("OTA: SHA-256 initialization failed");
        mbedtls_md_free(&sha);
        Update.abort();
        http.end();
        return false;
    }

    unsigned long lastData = millis();

    while (http.connected() && written < (size_t)contentLength)
    {
        size_t available = stream->available();

        if (available > 0)
        {
            size_t toRead = available;
            if (toRead > sizeof(buffer))
                toRead = sizeof(buffer);

            int readBytes = stream->readBytes(buffer, toRead);

            if (readBytes <= 0)
                break;

            size_t updateWritten = Update.write(buffer, readBytes);

            if (updateWritten != (size_t)readBytes)
            {
                Serial.println("OTA: Flash write failed");
                Update.abort();
                mbedtls_md_free(&sha);
                http.end();
                return false;
            }

            if (mbedtls_md_update(&sha, buffer, (size_t)readBytes) != 0)
            {
                Serial.println("OTA: SHA-256 update failed");
                Update.abort();
                mbedtls_md_free(&sha);
                http.end();
                return false;
            }

            written += readBytes;
            lastData = millis();

            int progress = (int)((written * 100ULL) / contentLength);
            Serial.printf("OTA: Download %d%%\n", progress);
        }
        else
        {
            if (millis() - lastData > 15000)
            {
                Serial.println("OTA: Download timeout");
                Update.abort();
                mbedtls_md_free(&sha);
                http.end();
                return false;
            }
            delay(10);
        }
    }

    uint8_t digest[32];
    const int shaFinishResult = mbedtls_md_finish(&sha, digest);
    mbedtls_md_free(&sha);
    http.end();

    if (shaFinishResult != 0)
    {
        Serial.println("OTA: SHA-256 finalization failed");
        Update.abort();
        return false;
    }

    if (written != (size_t)contentLength)
    {
        Serial.println("OTA: Incomplete firmware");
        Update.abort();
        return false;
    }

    char actualSHA[65];
    for (int i = 0; i < 32; i++)
        sprintf(actualSHA + (i * 2), "%02x", digest[i]);
    actualSHA[64] = '\0';

    String expected = expectedSHA;
    expected.toLowerCase();

    if (expected != String(actualSHA))
    {
        Serial.println("OTA: SHA-256 verification FAILED");
        Update.abort();
        return false;
    }

    if (!Update.end(true))
    {
        Serial.print("OTA: Finalize failed: ");
        Serial.println(Update.errorString());
        return false;
    }

    if (!Update.isFinished())
    {
        Serial.println("OTA: Update not finished");
        return false;
    }

    Serial.println("OTA: Firmware verified and installed");
    return true;
}

static void checkForUpdate()
{
    if (!otaCheckRequested || updateInProgress || WiFi.status() != WL_CONNECTED)
        return;

    if (millis() - lastOTACheck < OTA_CHECK_INTERVAL)
        return;

    lastOTACheck = millis();
    otaCheckRequested = false;

    HTTPClient http;

    if (!http.begin(VERSION_URL))
    {
        Serial.println("OTA: Version URL failed");
        return;
    }

    http.setTimeout(10000);
    int code = http.GET();

    if (code != HTTP_CODE_OK)
    {
        Serial.print("OTA: Version check failed: ");
        Serial.println(code);
        http.end();
        return;
    }

    String payload = http.getString();
    http.end();

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, payload);

    if (err)
    {
        Serial.println("OTA: Bad version.json");
        return;
    }

    const char* latestVersion = doc["version"] | "";
    int latestBuild = doc["build"] | 0;
    const char* firmwareFile = doc["firmware"] | "firmware.bin";
    const char* expectedSHA = doc["sha256"] | "";
    const char* channel = doc["channel"] | "stable";

    Serial.printf("OTA: Current %s (%d), Latest %s (%d), channel %s\n",
                  CURRENT_VERSION,
                  CURRENT_BUILD,
                  latestVersion,
                  latestBuild,
                  channel);

    if (!isNewerBuild(latestBuild))
    {
        Serial.println("OTA: Already latest");
        return;
    }

    if (latestVersion[0] == '\0' || expectedSHA[0] == '\0')
    {
        Serial.println("OTA: Missing update metadata");
        return;
    }

    Serial.printf("OTA: New firmware %s available\n", latestVersion);

    updateInProgress = true;
    updateFound = true;

    if (downloadAndFlash(String(firmwareFile), String(expectedSHA)))
    {
        Serial.println("OTA: Update complete. Restarting...");
        delay(1000);
        ESP.restart();
    }
    else
    {
        Serial.println("OTA: Update failed. Keeping current firmware.");
    }

    updateInProgress = false;
}

void otaSetup()
{
    loadWiFiCredentials();

    if (wifiSSID.length() == 0)
    {
        Serial.println("OTA Ready - configure Wi-Fi over Bluetooth");
        Serial.println("Commands: WIFI_SSID=... / WIFI_PASS=...");
    }
    else
    {
        Serial.println("OTA Ready");
    }

}

void otaLoop()
{
    handleBluetoothWiFiCommand();
    connectWiFi();
    checkForUpdate();

    if (!otaCheckRequested && otaSession && wifiSessionActive && WiFi.status() == WL_CONNECTED)
    {
        wifiSessionActive = false;
        otaSession = false;
        WiFi.disconnect(true, true);
        Serial.println("OTA: Wi-Fi disconnected after OTA check");
    }
}
