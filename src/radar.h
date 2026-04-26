#pragma once

#include <Arduino.h>
#include <SDI12.h>

void radarTask(void *parameter);
// ================= TIME CORE =================


// ================= CONFIG =================
#define SDI12_PIN 21

char SENSOR_ADDR = '0';   // after factory reset = 0

SDI12 sdi12(SDI12_PIN);

TaskHandle_t radarTaskHandle = NULL;
QueueHandle_t radarRequestQueue;
QueueHandle_t radarResultQueue;


// Radar Task priorities
#define RADAR_TASK_PRIORITY 2
#define RADAR_TASK_STACK 4 * 1024

// ================= LOW LEVEL =================
String readSDI12(uint32_t timeout = 2000) {
  String res = "";
  uint32_t start = millis();

  while (millis() - start < timeout) {
    while (sdi12.available()) {
      char c = sdi12.read();

      if (c == '\n' || c == '\r') {
        if (res.length()) return res;
      } else {
        res += c;
      }
    }
  }
  return res;
}

void sendCmd(String cmd, String title) {
  Serial.println("\n----------------------------------");
  Serial.println("📡 " + title);
  Serial.println(">>> " + cmd);

  sdi12.clearBuffer();
  sdi12.sendCommand(cmd);
}

// ================= FACTORY RESET =================
void factoryReset() {
  sendCmd(String(SENSOR_ADDR) + "XFDS!", "Factory Reset");

  String res = readSDI12(3000);
  Serial.println("<<< " + res);

  Serial.println("⚠️ Sensor Reset Done!");
  Serial.println("👉 Address is now: 0");
  Serial.println("👉 Units reset to FEET");
  Serial.println("👉 Samples reset to default");

  delay(3000); // allow reboot
}

// ================= BASIC =================
void scanSensor() {
  sendCmd("?!", "Scan Bus");
  String res = readSDI12();
  Serial.println("<<< " + res);
}

void sensorInfo() {
  sendCmd(String(SENSOR_ADDR) + "I!", "Sensor Info");
  String res = readSDI12(2000);
  Serial.println("<<< " + res);
}

// ================= POWER MODE =================
void setPowerHigh() {
  sendCmd(String(SENSOR_ADDR) + "XPMH!", "Set HIGH Power Mode");
  Serial.println("<<< " + readSDI12());
}

void setPowerLow() {
  sendCmd(String(SENSOR_ADDR) + "XPML!", "Set LOW Power Mode");
  Serial.println("<<< " + readSDI12());

  Serial.println("⚠️ LOW MODE: 65 sec warm-up required before measurement!");
}

// ================= CONFIG =================
void setUnitMeters() {
  sendCmd(String(SENSOR_ADDR) + "XSUM!", "Set Unit: Meters");
  Serial.println("<<< " + readSDI12());
}

void setUnitFeets() {
  sendCmd(String(SENSOR_ADDR) + "XSUFT!", "Set Unit: Meters");
  Serial.println("<<< " + readSDI12());
}

void setSamples(int n) {
  sendCmd(String(SENSOR_ADDR) + "XNSM3+" + String(n) + "!", "Set Samples");
  Serial.println("<<< " + readSDI12());
}

void getSamples() {
  sendCmd(String(SENSOR_ADDR) + "XNSM3!", "Get Samples");
  Serial.println("<<< " + readSDI12());
}

void setStageHeight(float h) {
  sendCmd(String(SENSOR_ADDR) + "XHAZ" + String(h, 2) + "!", "Set Stage");
  Serial.println("<<< " + readSDI12());
}

// ================= MEASUREMENT =================
bool detectRadar() {

    for (int attempt = 0; attempt < 3; attempt++) {

        Serial.printf("🔍 Detect attempt %d\n", attempt + 1);

        sdi12.clearBuffer();
        vTaskDelay(pdMS_TO_TICKS(100));

        // =========================
        // REAL SDI-12 ADDRESS CHECK
        // =========================
        sendCmd("?!", "Scan Bus");

        String scan = readSDI12(1200);

        Serial.println("Scan: " + scan);

        // 🔥 MUST contain valid SDI-12 address (0-9, a-z, A-Z)
        bool valid = false;

        for (char c : scan) {
            if ((c >= '0' && c <= '9') ||
                (c >= 'A' && c <= 'Z') ||
                (c >= 'a' && c <= 'z')) {
                valid = true;
                break;
            }
        }

        if (!valid) {
            Serial.println("⚠️ No valid SDI-12 address");
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }

        Serial.println("✅ Radar detected");
        return true;
    }

    Serial.println("❌ Radar not detected after retries");
    return false;
}

bool measureM3(String &rawData) {

    rawData = "";  // always reset

    // =========================
    // STEP 1: CHECK SENSOR
    // =========================
    if (!detectRadar()) {
        rawData = "RADAR_NOT_AVAILABLE";
        return false;
    }

    // =========================
    // STEP 2: MEASUREMENT
    // =========================
    for (int attempt = 0; attempt < 3; attempt++) {

        Serial.printf("🔁 Measurement attempt %d\n", attempt + 1);

        sdi12.clearBuffer();

        sendCmd(String(SENSOR_ADDR) + "M3!", "Start M3");

        String resp = readSDI12(2000);

        if (resp.length() < 4) continue;

        int t = resp.substring(1, 4).toInt();
        if (t <= 0) t = 3;

        vTaskDelay(pdMS_TO_TICKS((t + 1) * 1000));

        sdi12.clearBuffer();

        sendCmd(String(SENSOR_ADDR) + "D0!", "Read D0");

        rawData = readSDI12(2500);

        Serial.println("RAW: " + rawData);

        if (rawData.length() == 0) {
            rawData = "RADAR_EMPTY";
            continue;
        }

        int plusCount = 0;
        for (char c : rawData) if (c == '+') plusCount++;

        if (plusCount < 6) {
            rawData = "RADAR_INVALID";
            continue;
        }

        Serial.println("✅ Valid radar data");
        return true;
    }

    rawData = "RADAR_READ_ERROR";
    return false;
}

void radarTask(void *parameter) {

    RadarRequest req;
    RadarResult result;

    while (1) {

        if (xQueueReceive(radarRequestQueue, &req, portMAX_DELAY) == pdTRUE) {

            Serial.println("📡 RadarTask triggered");

            String data;

            bool ok = measureM3(data);

            result.success = ok;
            result.rawData = data;   // 🔥 ALWAYS SET EXPLICITLY

            if (!ok) {
                Serial.println("❌ Radar failed: " + data);
            } else {
                Serial.println("✅ Radar success");
            }

            xQueueSend(radarResultQueue, &result, portMAX_DELAY);
        }
    }
}

// ================= SETUP =================
void radar_setup() {
  Serial.begin(115200);
  delay(1000);

  Serial.println("\n🚀 RADAR FULL CONTROL SYSTEM");

  sdi12.begin();
  sdi12.clearBuffer();

  sensorInfo();
  setPowerLow();
  setSamples(60);

  radarRequestQueue = xQueueCreate(3, sizeof(RadarRequest));
  radarResultQueue  = xQueueCreate(3, sizeof(RadarResult));

  xTaskCreatePinnedToCore(radarTask, "Radar", RADAR_TASK_STACK, NULL, RADAR_TASK_PRIORITY, &radarTaskHandle, 1);

  Serial.println("\n✅ Setup Done\n");
}


//================= LOOP =================
/*
void loop() {
  Serial.println("\n=========== MEASUREMENT ===========");

  if (!measureM3()) {
    Serial.println("❌ Measurement Failed");
  }

  Serial.println("==================================");

  delay(65000);
}

void RadarTask(void* parameter) {
  while (true) {
    Serial.println("\n=========== MEASUREMENT ===========");

    if (!measureM3()) {
      Serial.println("❌ Measurement Failed");
    }

    Serial.println("==================================");

    for(int i = 0; i < 6; i++) {
      Serial.println("⏳ Waiting for next measurement "+String(i+1)+"/6");
      vTaskDelay(10000 / portTICK_PERIOD_MS);
    }
  }
}
*/