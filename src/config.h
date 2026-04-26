#pragma once

#include <Preferences.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <esp_task_wdt.h>

// ==================== Configuration ====================
#define OTA 1  // Set to 1 for OTA mode, 0 for normal mode
#define HW_VERSION "3.0"
#define FW_VERSION "V1.201"
#define OTA_DATE "260101"

#define WORK_PACKAGE "1242"
#define DEVICE_TYPE "03"
#define DEVICE_CODE_UPLOAD_DATE "260422"
#define DEVICE_SERIAL_ID "0313"

#define BATT_VOLTAGE_PIN 14
#define SOLAR_VOLTAGE_PIN 2

#define UNIQUE_DEVICE_ID WORK_PACKAGE DEVICE_TYPE DEVICE_CODE_UPLOAD_DATE DEVICE_SERIAL_ID

bool deviceArmed = true;  // Default to armed, can be changed via MQTT command

//Duplicalte from gsm.h for global access
QueueHandle_t mqttPublishQueue = NULL;
QueueHandle_t radarDataQueue = NULL;

String DEVICE_ID = "";
String MAC_FALLBACK_ID = "";

// Serial and SIM-A7670 pin config
#define SerialMon Serial
#define SerialAT Serial1
#define MODEM_TX 17
#define MODEM_RX 16
#define MODEM_PWR 15
#define ACLINE_PIN 34

#define ON HIGH
#define OFF LOW

// Timing Configuration
#define SEND_INTERVAL_MIN 15
#define SEND_INTERVAL_MS  (SEND_INTERVAL_MIN * 60000)
#define PRE_TRIGGER_MIN   3   // sensor needs time

const unsigned long TIME_FETCH_INTERVAL = 20000;

const unsigned long HEARTBEAT_INTERVAL = 10 * 60000UL;

const unsigned long GSM_ERROR_RETRY_DELAY = 10000UL;
unsigned long lastHeartbeat = 0;
unsigned long lastGsmErrorTime = 0;
unsigned long buttonHoldStart = 0;
bool buttonHolding = false;

static unsigned long lastHeartbeatTime = 0;
static unsigned long lastSendMillis = 0;
static unsigned long lastTimeFetch = 0;
static unsigned long lastValidTime = 0;

// State flags
static bool timeValid = false;
static bool millisSynced = false;

// Trigger guards
static int lastScanMinute = -1;
static int lastSendMinute = -1;

// System State
volatile bool mqttConnected = false;
volatile bool gprsConnected = false;
volatile bool deviceOnline = false;
volatile bool otaInProgress = false;
volatile bool tasksSuspended = false;
bool modemWasInitialized = false;


// ==================== Global Variables ====================
const char* MQTT_EM_HB = "DMA-RADAR/HB";
const char* MQTT_EM_PUB = "DMA-RADAR/PUB";
const char* MQTT_AC_SUB = "DMA-RADAR/SUB/";
const char* MQTT_AC_ACK = "DMA-RADAR/ACK";

struct MQTTMessage {
    char topic[50];
    char payload[128];
};

struct RadarData {
    char data[100];
};

struct RadarMeasure {
    int sensor_id;
    float stage;
    float distance;
    float deviation;
    float outlier;
    float goodSample;
    float voltage;
};

typedef struct {
    bool trigger;
} RadarRequest;

struct RadarResult {
    bool success;
    String rawData;
};

enum RadarState {
    RADAR_IDLE,
    RADAR_MEASURING,
    RADAR_READY
};

bool radarAvailable = false;

struct DateTime {
    int year;
    int month;
    int day;
    int hour;
    int minute;
    int second;
};

// Helper functions
String getMACDeviceID();

String getMACDeviceID() {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char macStr[13];
    sprintf(macStr, "%02X%02X%02X%02X%02X%02X",
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return String(macStr);
}
