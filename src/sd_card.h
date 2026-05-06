#pragma once
#include <SPI.h>
#include <SD.h>

#define SD_CS 5   // change if needed

bool sdReady = false;

void sendRadarAck(String type, String value) {
    MQTTMessage msg;
    snprintf(msg.topic, sizeof(msg.topic), "%s", MQTT_RADAR_ACK);

    String payload = String(DEVICE_ID) + "," + type + ":" + value;

    snprintf(msg.payload, sizeof(msg.payload), "%s", payload.c_str());

    if (xQueueSend(mqttPublishQueue, &msg, pdMS_TO_TICKS(100)) == pdTRUE) {
        SerialMon.println("MQTT ACK Sent: " + payload);
    }
}

bool initSD(uint8_t maxRetries = 5) {

    for (uint8_t attempt = 1; attempt <= maxRetries; attempt++) {

        Serial.printf("💾 SD init attempt %d/%d...\n", attempt, maxRetries);

        SPI.end();
        vTaskDelay(pdMS_TO_TICKS(100));
        SPI.begin();

        if (SD.begin(SD_CS)) {

            Serial.println("✅ SD Card initialized");
            sdReady = true;
            return true;
        }

        Serial.println("⚠️ SD init failed → retrying...");

        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    Serial.println("❌ SD Card failed after retries");
    sdReady = false;
    return false;
}

String getLogFileName() {

    // timestamp = YYMMDDHHMMSS

    // int year  = 2000 + timestamp.substring(0, 2).toInt();
    // int month = timestamp.substring(2, 4).toInt();

    char filename[20];
    snprintf(filename, sizeof(filename), "backup.csv");

    return String(filename);
}

void logToSD(const String &payload, const String &timestamp, int aos) {

    if (!sdReady) {
        Serial.println("⚠️ SD not ready, skipping log");
        return;
    }

    String filename = getLogFileName();
    String fullPath = "/" + filename;

    if (!SD.exists(fullPath)) {
        Serial.println("📄 New file → adding header");

        File file = SD.open(fullPath, FILE_WRITE);
        if (file) {
            file.println("device_id,payload,aos");
            file.close();
        }
    }

    File file = SD.open(fullPath, FILE_APPEND);

    if (!file) {
        Serial.println("❌ SD open failed");
        return;
    }

    file.print(payload);
    file.print(",");
    file.println(aos);

    file.flush();
    file.close();

    Serial.println("💾 Logged safely");
}



void sendSDFileList() {

    if (!sdReady) {
        sendRadarAck("SD_ERROR", "NOT_READY");
        return;
    }

    File root = SD.open("/");

    if (!root) {
        sendRadarAck("SD_ERROR", "OPEN_ROOT_FAIL");
        return;
    }

    File file = root.openNextFile();

    while (file) {

        if (!file.isDirectory()) {

            sendRadarAck("SD_FILE", file.name());
            vTaskDelay(pdMS_TO_TICKS(100));  // small delay
        }

        file = root.openNextFile();
    }

    sendRadarAck("SD_FILE_LIST", "DONE");

    root.close();
}

void sendSDFileData(const String &filename) {

    if (!sdReady) {
        sendRadarAck("SD_ERROR", "NOT_READY");
        return;
    }

    File file = SD.open("/" + filename);

    if (!file) {
        sendRadarAck("SD_ERROR", "FILE_NOT_FOUND");
        return;
    }

    sendRadarAck("SD_FILE_START", filename);

    String line = "";

    while (file.available()) {

        char c = file.read();

        if (c == '\n') {

            line.trim();

            if (line.length() > 0) {
                sendRadarAck("SD_DATA", line);
                vTaskDelay(pdMS_TO_TICKS(200));   // 🔥 your requirement
            }

            line = "";
        } else {
            line += c;
        }
    }

    // last line (if no newline at end)
    if (line.length() > 0) {
        sendRadarAck("SD_DATA", line);
    }

    sendRadarAck("SD_FILE_END", filename);

    file.close();
}
