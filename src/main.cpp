#include "config.h"
#include "gsm.h"
#include "led.h"
#include "radar.h"
#include "time.h"
#include "sd_card.h"

Preferences preferences;

void publishData(const String &rawData, const String &timestamp);
void sendRadarAck(String type, String value);

// ==================== FreeRTOS Configuration ====================

// Task handles
TaskHandle_t mainTaskHandle = NULL;

// Main Task priorities
#define MAIN_TASK_PRIORITY 2

// Main Task stack sizes
#define MAIN_TASK_STACK 4096

// Queue sizes
#define MQTT_PUB_QUEUE_SIZE 20
#define RADAR_DATA_QUEUE_SIZE 10

//Function prototypes
void mainTask(void* parameter);

// ==================== Setup ====================
void setup() {
    SerialMon.begin(115200);
    delay(100);

    SerialMon.println("\n====================================");
    SerialMon.println("  ==    DMA IoT Security GATEWAY    ==");
    SerialMon.println("--------------------------------------");
    SerialMon.printf ("  ==      FW Version: %s        ==", FW_VERSION);
    SerialMon.println();
    SerialMon.printf ("  ==      HW Version: %s        ==", HW_VERSION);
    SerialMon.println();
    SerialMon.println("  ====================================\n");
    SerialMon.println();
    
    FastLED_setup();
        
    pinMode(ACLINE_PIN, INPUT);  
    
    // Get MAC address for fallback ID
    MAC_FALLBACK_ID = getMACDeviceID();
    SerialMon.println("MAC Fallback ID: " + MAC_FALLBACK_ID);

    // Read or set Device ID
    #if OTA
        preferences.begin("device", true);
        DEVICE_ID = preferences.getString("DID", MAC_FALLBACK_ID);
        preferences.end();
        SerialMon.println("[OTA MODE] Read-only mode: DEVICE_ID = " + DEVICE_ID);
    #else
        preferences.begin("device", false);
        DEVICE_ID = preferences.getString("DID", "");

        if (DEVICE_ID.isEmpty() || DEVICE_ID != UNIQUE_DEVICE_ID) {
            SerialMon.println("[NORMAL MODE] Invalid or missing ID. Writing new ID...");
            DEVICE_ID = UNIQUE_DEVICE_ID;
            preferences.putString("DID", DEVICE_ID);
        }
        preferences.end();
    #endif

    SerialMon.println("Final Device ID: " + DEVICE_ID);
    SerialMon.println("=================================\n");

    preferences.begin("device_config", false);
    deviceArmed = preferences.getBool("armed", true);
    SerialMon.println("Device Armed?: " + String(deviceArmed ? "Yes" : "No"));
    preferences.end();

    GSM_setup();
    radar_setup();
    if (!initSD(5)) {
        Serial.println("⚠️ SD not available → logging disabled");
    } else {
        Serial.println("💾 SD ready for logging");
    }

    pinMode(BATT_VOLTAGE_PIN, INPUT);
    pinMode(SOLAR_VOLTAGE_PIN, INPUT);

    mqttPublishQueue = xQueueCreate(MQTT_PUB_QUEUE_SIZE, sizeof(MQTTMessage));

    // Set initial LED state
    sendLedCommand(LED_OFFLINE);

    // Create tasks
    xTaskCreatePinnedToCore(mainTask, "MainTask", MAIN_TASK_STACK, NULL, MAIN_TASK_PRIORITY, &mainTaskHandle, 1);

    SerialMon.println("Setup complete!!!");
    SerialMon.println("=================================\n");
}

void loop() {
    // FreeRTOS scheduler takes over - nothing to do here
    vTaskDelay(pdMS_TO_TICKS(1000));
}

// ==================== Task Implementations ====================

void mainTask(void* parameter) {

    SerialMon.println("Main Task started");

    static DateTime now;

    static String radarRaw = "";
    // static RadarState radarState = RADAR_IDLE;

    static unsigned long lastSendMillis = 0;

    RadarResult radarResult;
    
    while (1) {

        // =========================
        // OTA SAFE
        // =========================
        if (otaInProgress) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        // =========================
        // HEARTBEAT
        // =========================
        if (millis() - lastHeartbeatTime >= HEARTBEAT_INTERVAL) {
            if (deviceOnline) {
                publishHeartbeat();
                sendLedCommand(LED_HEARTBEAT);
                lastHeartbeatTime = millis();
            }
        }

        // =========================
        // TIME FETCH
        // =========================
        if (gprsConnected && millis() - lastTimeFetch >= TIME_FETCH_INTERVAL) {

            if (getDateTime(now)) {

                timeValid = true;
                lastValidTime = millis();

                Serial.printf("Date: %02d/%02d/%02d Time: %02d:%02d:%02d\n",
                              now.day, now.month, now.year,
                              now.hour, now.minute, now.second);

                if (!millisSynced) {
                    syncMillisWithGSM(now);
                    millisSynced = true;
                }

            } else {
                Serial.println("Time fetch failed");
            }

            lastTimeFetch = millis();
        }

        // =========================
        // TIME VALIDITY
        // =========================
        if (millis() - lastValidTime > 60000) {
            timeValid = false;
            millisSynced = false;
        }

        // =========================
        // 📥 RECEIVE RADAR RESULT
        // =========================
        if (xQueueReceive(radarResultQueue, &radarResult, 0) == pdTRUE) {

            radarRaw = radarResult.rawData;

            if (radarResult.success) {

                radarState = RADAR_READY;

                Serial.println("===================================");
                Serial.println("📊 Radar Result: " + radarRaw);
                Serial.println("Radar State: " + String(radarState));
                Serial.println("✅ Radar success");
                Serial.println("===================================");
                Serial.println();

                // 🔥🔥🔥 CRITICAL FIX: SEND LATE DATA IMMEDIATELY
                if (timeValid) {
                    // if ((now.minute % SEND_INTERVAL_MIN == 0) &&
                    // (now.minute != lastSendMinute)){
                        
                    // } else {
                    //     Serial.println("⏳ Not time yet → waiting for scheduled send");
                    // }

                    Serial.println("⚡ Late data → sending immediately");

                    char timeData[20];

                    snprintf(timeData, sizeof(timeData),
                             "%02d%02d%02d%02d%02d%02d",
                             now.year % 100,
                             now.month,
                             now.day,
                             now.hour,
                             now.minute,
                             now.second);

                    publishData(radarRaw, timeData);

                    radarState = RADAR_IDLE;   // consume after send
                }

            } else {

                radarState = RADAR_IDLE;

                Serial.println("❌ Radar failed");
                Serial.println("===================================");
                Serial.println();
            }
        }

        // =========================
        // 🔥 MAIN SCHEDULER
        // =========================
        if (timeValid) {

            // -------- PRE-TRIGGER --------
            if (((now.minute + PRE_TRIGGER_MIN) % SEND_INTERVAL_MIN == 0) &&
                (now.minute != lastScanMinute)) {

                lastScanMinute = now.minute;

                if (radarState == RADAR_IDLE) {

                    Serial.println("📤 Requesting radar scan");

                    RadarRequest req;
                    req.trigger = true;

                    xQueueSend(radarRequestQueue, &req, 0);

                    radarState = RADAR_MEASURING;
                }
            }

            // -------- FINAL SEND --------
            if ((now.minute % SEND_INTERVAL_MIN == 0) &&
                (now.minute != lastSendMinute)) {

                lastSendMinute = now.minute;

                Serial.println("📡 Send Data");

                char timeData[20];

                snprintf(timeData, sizeof(timeData),
                         "%02d%02d%02d%02d%02d%02d",
                         now.year % 100,
                         now.month,
                         now.day,
                         now.hour,
                         now.minute,
                         now.second);

                if (radarState == RADAR_MEASURING) {

                    Serial.println("⏳ Measuring → delay send");

                    lastSendMinute = -1;   // retry next loop

                }
                else if (radarState == RADAR_READY) {

                    Serial.println("✅ Sending radar data");

                    publishData(radarRaw, timeData);

                    radarState = RADAR_IDLE;
                }
                else {

                    Serial.println("❌ No data → sending ERROR");

                    publishData(radarRaw, timeData);
                }
            }

            // -------- LATE SYNC FIX --------
            int expectedScanMinute = now.minute - PRE_TRIGGER_MIN;
            if (expectedScanMinute < 0) expectedScanMinute += 60;

            if ((now.minute % SEND_INTERVAL_MIN == 0) &&
                (lastScanMinute != expectedScanMinute)) {

                Serial.println("Late sync check");

                if (radarState == RADAR_IDLE) {

                    Serial.println("⚡ Late sync → request scan");

                    RadarRequest req;
                    req.trigger = true;

                    xQueueSend(radarRequestQueue, &req, 0);

                    radarState = RADAR_MEASURING;
                    lastScanMinute = expectedScanMinute;
                }
                else {
                    Serial.println("⏳ Already measuring/ready → skip");
                }
            }

        } else {

            // =========================
            // FALLBACK MODE
            // =========================

            unsigned long elapsed = millis() - lastSendMillis;

            static bool scanRequested = false;

            if (elapsed >= (SEND_INTERVAL_MS - PRE_TRIGGER_MIN * 60000) &&
                elapsed < SEND_INTERVAL_MS) {

                if (!scanRequested && radarState == RADAR_IDLE) {

                    Serial.println("Fallback: Request scan");

                    RadarRequest req;
                    req.trigger = true;

                    xQueueSend(radarRequestQueue, &req, 0);

                    radarState = RADAR_MEASURING;
                    scanRequested = true;
                }

            } else {
                scanRequested = false;
            }

            if (elapsed >= SEND_INTERVAL_MS) {

                lastSendMillis = millis();

                Serial.println("Fallback: Send");

                if (radarState == RADAR_MEASURING) {

                    Serial.println("⏳ Measuring → delay send");

                    lastSendMillis -= 2000;

                }
                else if (radarState == RADAR_READY) {

                    publishData(radarRaw, "NO_TIME");

                    radarState = RADAR_IDLE;
                }
                else {

                    publishData(radarRaw, "NO_TIME");
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

//================================================================

// ==================== MQTT Callback ====================
void mqttCallback(char* topic, byte* payload, unsigned int length) {
    sendLedCommand(LED_MQTT_RECEIVE);
    String message;
    for (unsigned int i = 0; i < length; i++) {
        message += (char)payload[i];
    }
    message.trim();

    Serial.println("\n========== MQTT Message Received ==========");
    Serial.print("Topic: ");
    Serial.println(topic);
    Serial.print("Payload: ");
    Serial.println(message);
    Serial.println("==========================================\n");

    message.trim();           // Removes leading/trailing whitespace
    message.replace(" ", ""); // Removes all internal spaces
    Serial.println("📥 Message: " + message);

    //=============GENERAL COMMANDS================
    //============================================//

    // -------- HEARTBEAT / PING --------
    if(message == "ping" || message == "hb") {
        Serial.println("MQTT Command: Ping received");
        publishHeartbeat();
        sendLedCommand(LED_PING_ACK);
        return;
    }

    // -------- ARM/DISARM --------
    if(message == "arm:1") {
        Serial.println("MQTT Command: Arm device");
        deviceArmed = true;

        preferences.begin("device_config", false);
        preferences.putBool("armed", true);
        SerialMon.println("Device Armed?: " + String(deviceArmed ? "Yes" : "No"));
        preferences.end();

        publishHeartbeat();

        return;
    }

    if(message == "arm:0") {
        Serial.println("MQTT Command: Disarm device");
        deviceArmed = false;

        preferences.begin("device_config", false);
        preferences.putBool("armed", false);
        SerialMon.println("Device Armed?: " + String(deviceArmed ? "Yes" : "No"));
        preferences.end();

        publishHeartbeat();
        return;
    }

    //================SD CARD COMMANDS================
    //=============================================//
    if (message == "sd:file_list") {

        sendSDFileList();
    }
    
    if (message.startsWith("sd:getfile:")) {

        String filename = message.substring(String("sd:getfile:").length());

        Serial.println("📂 Request file: " + filename);

        sendSDFileData(filename);
    }

    //===============RADAR COMMANDS=================
    //=============================================//

    if(message == "radar:measure") {
        Serial.println("MQTT Command: Force radar measurement");
        String payload = "";

        RadarRequest req;
        // static RadarState radarState = RADAR_IDLE;
        req.trigger = true;

        if (radarState == RADAR_IDLE) {
            payload = "FORCE_MEASURE Please Wait for up to 3 Minutes";
            sendRadarAck("RADAR_COMMAND", payload);

            Serial.println("📤 Requesting radar force scan");

            RadarRequest req;
            req.trigger = true;

            xQueueSend(radarRequestQueue, &req, 0);

            radarState = RADAR_MEASURING;
            return;
        }
        else {
            Serial.println("⏳ Already measuring → cannot force");
            payload = "ALREADY_MEASURING → cannot force";
            sendRadarAck("RADAR_COMMAND", payload);
            return;
        }
    }

    // ---------- SCAN ----------
    if(message == "radar:scan") {
        sendRadarAck("RADAR_SCAN", scanSensor());
    }

    // ---------- SENSOR INFO ----------
    if(message == "radar:info") {
        sendRadarAck("RADAR_INFO", getSensorInfo());
    }

    // ---------- FACTORY RESET ----------
    if(message == "radar:factoryreset") {
        bool success = factoryReset();

        if(success) {
            sendRadarAck("RADAR_FACTORY_RESET", "SUCCESS");
        } else {
            sendRadarAck("RADAR_FACTORY_RESET", "FAILED");
        }
    }

    // ---------- UNIT SET ----------
    if(message == "radar:setunit:meters") {

        bool success = setUnitMeters();

        if(success) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_UNIT", getUnit());
        } else {
            sendRadarAck("RADAR_UNIT", "FAILED");
        }
    }

    if(message == "radar:setunit:feet") {

        bool success = setUnitFeets();

        if(success) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_UNIT", getUnit());
        } else {
            sendRadarAck("RADAR_UNIT", "FAILED");
        }
    }

    // ---------- UNIT GET ----------
    if(message == "radar:getunit") {
        sendRadarAck("RADAR_UNIT", getUnit());
    }

    // ---------- POWER SET ----------
    if(message == "radar:setpower:high") {

        bool success = setPowerHigh();

        if(success) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_POWER_MODE", getPowerMode());
        } else {
            sendRadarAck("RADAR_POWER_MODE", "FAILED");
        }
    }

    if(message == "radar:setpower:low") {

        bool success = setPowerLow();

        if(success) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_POWER_MODE", getPowerMode());
        } else {
            sendRadarAck("RADAR_POWER_MODE", "FAILED");
        }
    }

    // ---------- POWER GET ----------
    if(message == "radar:getpowermode") {
        sendRadarAck("RADAR_POWER_MODE", getPowerMode());
    }

    // ---------- SET SAMPLES ----------
    if (message.startsWith("radar:setsamples:")) {

        int samples = message.substring(String("radar:setsamples:").length()).toInt();

        if (samples <= 2 || samples > 720) {
            sendRadarAck("RADAR_SET_SAMPLES", "INVALID");
            return;
        }

        bool success = setSamples(samples);

        if(success) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_SET_SAMPLES", getSamples());
        } else {
            sendRadarAck("RADAR_SET_SAMPLES", "FAILED");
        }
    }

    // ---------- GET SAMPLES ----------
    if(message == "radar:getsamples") {
        sendRadarAck("RADAR_SAMPLES", getSamples());
    }

    // ---------- SET STAGE HEIGHT ----------
    if (message.startsWith("radar:setstage:")) {

        float height = message.substring(String("radar:setstage:").length()).toFloat();

        if (height <= 0) {
            sendRadarAck("RADAR_STAGE", "INVALID");
            return;
        }

        bool success = setStageHeight(height);

        if(success) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_STAGE", getStageHeight());
        } else {
            sendRadarAck("RADAR_STAGE", "FAILED");
        }
    }

    // ---------- GET STAGE HEIGHT ----------
    if(message == "radar:getstage") {
        sendRadarAck("RADAR_STAGE", getStageHeight());
    }
    
    // ---------- DMA CONFIG ----------
    if(message == "radar:dmaconfig") {

        Serial.println("==================================");
        Serial.println("Applying DMA Config...");

        // ---------- 1. POWER LOW ----------
        bool powerOk = setPowerLow();
        if(powerOk) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_POWER_MODE", getPowerMode());
        } else {
            sendRadarAck("RADAR_POWER_MODE", "FAILED");
        }

        // ---------- 2. UNIT METERS ----------
        bool unitOk = setUnitMeters();
        if(unitOk) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_UNIT", getUnit());
        } else {
            sendRadarAck("RADAR_UNIT", "FAILED");
        }

        // ---------- 3. SAMPLES = 60 ----------
        bool sampleOk = setSamples(60);
        if(sampleOk) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_SET_SAMPLES", getSamples());
        } else {
            sendRadarAck("RADAR_SET_SAMPLES", "FAILED");
        }

        // ---------- 4. STAGE = 25.00 ----------
        bool stageOk = setStageHeight(25.00);
        if(stageOk) {
            vTaskDelay(pdMS_TO_TICKS(200));
            sendRadarAck("RADAR_STAGE", getStageHeight());
        } else {
            sendRadarAck("RADAR_STAGE", "FAILED");
        }

        Serial.println("DMA Config Done!");
    }


    //=============END RADAR COMMANDS================

    else if(message.startsWith("ota")) {
        Serial.println("MQTT Command: OTA update received");
        firmwareUrl = defaultFirmwareUrl;
        createOTATask();
        return;
    }

    else if (message.startsWith("http://") || message.startsWith("https://")) {
        firmwareUrl = message;
        createOTATask();
        return;
    } else if (message.startsWith("ota ")) {
        String link = message.substring(4);
        link.trim();
        if (link.startsWith("http://") || link.startsWith("https://")) {
            firmwareUrl = link;
            createOTATask();
            return;
        }
    }
    
}
//==================================================================

// HB = 1191032506160004,FWV:V1.201,HWV:3.0,ARMED:1,DATA_TYPE:gsm,AC_LINE:0,SD_LOGING:1,HEALTH:123456,UP_TIME:789Min,RSSI:-20
void publishHeartbeat() {
    MQTTMessage hbMsg;
    snprintf(hbMsg.topic, sizeof(hbMsg.topic), "%s", MQTT_RADAR_HB);
    uint8_t rssi = modem.getSignalQuality();
    int health = ESP.getFreeHeap();
    int uptime_m = millis() / 60000;

    bool acLine = digitalRead(ACLINE_PIN) == HIGH ? true : false;
    bool wifiActive = false;
    bool gsmActive = true;

    String payload = String(DEVICE_ID) +  + 
                        ",FWV:" + FW_VERSION +
                        ",HWV:" + HW_VERSION +
                        ",ARMED:" + (deviceArmed ? "1" : "0") +
                        ",DATA_TYPE:" + (gsmActive ? "gsm" : "ERROR") + 
                        ",AC_LINE:" + (acLine ? "1" : "0") + 
                        ",SD_LOGING:" + (sdReady ? "1" : "0") +
                        ",HEALTH:" + String(health) +
                        ",UP_TIME:" + String(uptime_m) + "Min" +
                        ",RSSI:" + String(rssi);

    Serial.println(payload);
    snprintf(hbMsg.payload, sizeof(hbMsg.payload), "%s", payload.c_str());
    
    if (xQueueSend(mqttPublishQueue, &hbMsg, pdMS_TO_TICKS(100)) == pdTRUE) {
        SerialMon.println("MainTask: Heartbeat queued");
    }
}

void publishData(const String &rawData, const String &timestamp) {

    MQTTMessage dataMsg;

    String safeData = rawData;

    if (safeData.length() == 0) {
        safeData = "ERROR_RADAR_READING";
    }

    snprintf(dataMsg.topic, sizeof(dataMsg.topic), "%s", MQTT_RADAR_PUB);

    String payload = String(DEVICE_ID) + "," + safeData;

    int battSum = 0;
    int solarSum = 0;

    for (int i = 0; i < 10; i++) {
        battSum += analogRead(BATT_VOLTAGE_PIN);
        solarSum += analogRead(SOLAR_VOLTAGE_PIN);
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    float battVoltage = (battSum / 10.0 / 4095.0) * 3.3 * 5.65;
    float solarVoltage = (solarSum / 10.0 / 4095.0) * 3.3 * 5.60;

    payload += "+" + String(battVoltage, 2);
    payload += "+" + String(solarVoltage, 2);
    payload += "+" + timestamp;

    snprintf(dataMsg.payload, sizeof(dataMsg.payload), "%s", payload.c_str());

    xQueueSend(mqttPublishQueue, &dataMsg, pdMS_TO_TICKS(100));

    radarState = RADAR_IDLE;  // reset state after send

    // =========================
    // 🔥 SD LOGGING PART
    // =========================

    int aos = deviceOnline ? 1 : 0;   // your flag

    logToSD(payload, timestamp, aos);
}

// ==================== Helper Functions ====================
void suspendAllTasks() {
    if (xSemaphoreTake(taskSuspendMutex, portMAX_DELAY)) {
        otaInProgress = true;
        tasksSuspended = true;
        
        vTaskSuspend(mainTaskHandle);
        vTaskSuspend(networkTaskHandle);
        // LED task continues to show OTA status
        
        xSemaphoreGive(taskSuspendMutex);
        SerialMon.println("All tasks suspended for OTA");
    }
}

void resumeAllTasks() {
    if (xSemaphoreTake(taskSuspendMutex, portMAX_DELAY)) {
        otaInProgress = false;
        tasksSuspended = false;
        
        vTaskResume(mainTaskHandle);
        vTaskResume(networkTaskHandle);

        xSemaphoreGive(taskSuspendMutex);
        SerialMon.println("All tasks resumed");
    }
}

// ==================== OTA Functions ====================
bool checkForNewFirmware() {
    SerialMon.println("OTA: Checking for new firmware...");
    
    // Implement your firmware version check logic here
    // This should compare current FW_VERSION with server version
    
    return true;  // Return true if new firmware is available
    // return false;  // Return true if new firmware is available
}

bool parseURL(String url, String &host, String &path, int &port)
{
    port = 80;

    // Remove protocol
    if (url.startsWith("http://")) {
        url.remove(0, 7);
    }
    else if (url.startsWith("https://")) {
        url.remove(0, 8);
        port = 443;
    }

    int slashIndex = url.indexOf('/');
    if (slashIndex == -1) return false;

    String hostPort = url.substring(0, slashIndex);
    path = url.substring(slashIndex);

    // Check if port exists
    int colonIndex = hostPort.indexOf(':');

    if (colonIndex != -1) {
        host = hostPort.substring(0, colonIndex);
        port = hostPort.substring(colonIndex + 1).toInt();
    } else {
        host = hostPort;
    }

    return true;
}

bool performOTAUpdate() {
    SerialMon.println("\n[OTA] Starting OTA update");

    String host;
    String path;
    int port;

    if (!parseURL(firmwareUrl, host, path, port)) {
        SerialMon.println("[OTA] URL parse failed");
        return false;
    }

    SerialMon.printf("[OTA] Host: %s\n", host.c_str());
    SerialMon.printf("[OTA] Path: %s\n", path.c_str());
    
    // DON'T disconnect GSM here - OTA needs active connection!
    // Keep GPRS connected throughout OTA
    
    // Create a dedicated client for OTA
    TinyGsmClient otaClient(modem);
    
    unsigned long otaStartTime = millis();
    const unsigned long OTA_TOTAL_TIMEOUT = 300000; // 5 minutes total timeout
    
    // ========== STEP 1: CONNECT TO OTA SERVER ==========
    // SerialMon.printf("[OTA] Connecting to %s:%d\n", otaHost, otaPort);
    SerialMon.printf("[OTA] Connecting to %s:%d\n", host.c_str(), port);
    
    int connectAttempts = 0;
    bool serverConnected = false;
    
    while (connectAttempts < 3 && !serverConnected) {
        connectAttempts++;
        SerialMon.printf("[OTA] Connection attempt %d/3\n", connectAttempts);
        
        if (otaClient.connect(host.c_str(), port)) {
            serverConnected = true;
            SerialMon.println("[OTA] Connected to server");
        } else {
            SerialMon.println("[OTA] Connection failed");
            if (connectAttempts < 3) {
                delay(2000);
                
                // Check if GSM is still connected
                if (!modem.isGprsConnected()) {
                    SerialMon.println("[OTA] GPRS lost during OTA, aborting");
                    return false;
                }
            }
        }
    }
    
    if (!serverConnected) {
        SerialMon.println("[OTA] Failed to connect to server");
        otaClient.stop();
        return false;
    }
    
    // ========== STEP 2: SEND HTTP REQUEST ==========
    SerialMon.printf("[OTA] Requesting firmware: %s\n", path.c_str());
    
    String request = String("GET ") + path + " HTTP/1.1\r\n" +
                    "Host: " + host.c_str() + "\r\n" +
                    "User-Agent: GMS32-OTA\r\n" +
                    "Connection: keep-alive\r\n" +
                    "\r\n";
    
    otaClient.print(request);
    
    // ========== STEP 3: PARSE HTTP RESPONSE ==========
    unsigned long headerTimeout = millis();
    const unsigned long HEADER_TIMEOUT = 10000;
    bool headersComplete = false;
    int contentLength = 0;
    bool httpOK = false;
    
    SerialMon.println("[OTA] Waiting for HTTP response...");
    
    while (millis() - headerTimeout < HEADER_TIMEOUT && !headersComplete) {
        if (otaClient.available()) {
            String line = otaClient.readStringUntil('\n');
            line.trim();
            
            SerialMon.println("[OTA HDR] " + line);
            
            if (line.length() == 0) {
                // Empty line indicates end of headers
                headersComplete = true;
                break;
            }
            
            if (line.startsWith("HTTP/1.")) {
                if (line.indexOf("200") > 0) {
                    httpOK = true;
                }
            }
            
            if (line.startsWith("Content-Length:")) {
                contentLength = line.substring(15).toInt();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    
    if (!headersComplete) {
        SerialMon.println("[OTA] HTTP header timeout");
        otaClient.stop();
        return false;
    }
    
    if (!httpOK) {
        SerialMon.println("[OTA] HTTP not OK");
        otaClient.stop();
        return false;
    }
    
    if (contentLength <= 0) {
        SerialMon.println("[OTA] Invalid content length");
        otaClient.stop();
        return false;
    }
    
    SerialMon.printf("[OTA] Firmware size: %d bytes\n", contentLength);
    
    // ========== STEP 4: PREPARE UPDATE ==========
    if (!Update.begin(contentLength, U_FLASH)) {
        SerialMon.printf("[OTA] Update.begin failed: %s\n", Update.errorString());
        otaClient.stop();
        return false;
    }
    
    // ========== STEP 5: DOWNLOAD FIRMWARE ==========
    uint8_t buffer[512];
    size_t totalWritten = 0;
    unsigned long lastDataTime = millis();
    unsigned long lastProgressTime = millis();
    const unsigned long DATA_TIMEOUT = 60000; // 30 seconds timeout between data
    const unsigned long PROGRESS_INTERVAL = 1000; // Update progress every second
    
    SerialMon.printf("[OTA] Firmware URL: %s\n", firmwareUrl.c_str());
    SerialMon.println("[OTA] Starting firmware download...");
    
    while (totalWritten < contentLength) {
        // Check total timeout
        if (millis() - otaStartTime > OTA_TOTAL_TIMEOUT) {
            SerialMon.printf("[OTA] Total OTA timeout (%lu ms)\n", millis() - otaStartTime);
            Update.abort();
            otaClient.stop();
            return false;
        }
        
        // Check if GSM is still connected
        if (!modem.isGprsConnected()) {
            SerialMon.println("[OTA] GPRS connection lost during download");
            Update.abort();
            otaClient.stop();
            return false;
        }
        
        // Read available data
        if (otaClient.available()) {
            lastDataTime = millis();
            
            int bytesAvailable = otaClient.available();
            int toRead = min(min(bytesAvailable, (int)sizeof(buffer)), 
                           (int)(contentLength - totalWritten));
            
            if (toRead > 0) {
                int bytesRead = otaClient.read(buffer, toRead);
                
                if (bytesRead > 0) {
                    // Write to flash
                    if (Update.write(buffer, bytesRead) != bytesRead) {
                        SerialMon.printf("[OTA] Write error at byte %d\n", totalWritten);
                        Update.abort();
                        otaClient.stop();
                        return false;
                    }
                    
                    totalWritten += bytesRead;
                    
                    // Show progress
                    if (millis() - lastProgressTime > PROGRESS_INTERVAL) {
                        float percent = (100.0 * totalWritten) / contentLength;
                        SerialMon.printf("[OTA] Progress: %.1f%% (%d/%d bytes)\n", 
                                       percent, totalWritten, contentLength);
                        lastProgressTime = millis();
                    }
                }
            }
        } else {
            // No data available, small delay
            vTaskDelay(pdMS_TO_TICKS(100));
            
            // Check for data timeout
            if (millis() - lastDataTime > DATA_TIMEOUT) {
                SerialMon.printf("[OTA] Data timeout after %lu ms (at %d/%d bytes)\n", 
                               millis() - lastDataTime, totalWritten, contentLength);
                Update.abort();
                otaClient.stop();
                return false;
            }
        }
        
        // Feed watchdog
        esp_task_wdt_reset();
    }
    
    // ========== STEP 6: FINALIZE UPDATE ==========
    SerialMon.println("\n[OTA] Download complete, finalizing...");
    
    if (!Update.end()) {
        SerialMon.printf("[OTA] Update.end failed: %s\n", Update.errorString());
        otaClient.stop();
        return false;
    }
    
    if (!Update.isFinished()) {
        SerialMon.println("[OTA] Update not finished");
        otaClient.stop();
        return false;
    }
    
    SerialMon.println("[OTA] Firmware update successful!");
    otaClient.stop();
    
    // Wait a moment and restart
    SerialMon.println("[OTA] Restarting in 3 seconds...");
    delay(3000);
    
    ESP.restart();
    
    return true; // Never reaches here
}

