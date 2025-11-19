/*
  FaceAccessPro.ino
  ESP32-CAM (AI-Thinker) sketch to capture JPEG frames and POST to server /api/recognize
  On "granted" response, sends a POST to DOOR_CONTROLLER_URL to instruct unlock (with API key)
  Typical use: ESP32-CAM performs FR -> server decides -> ESP32S (door node) unlocks
*/

#include <WiFi.h>
#include <HTTPClient.h>
#include "esp_camera.h"
#define CAMERA_MODEL_AI_THINKER
#include "camera_pins.h" // include your camera_pins.h for AI-Thinker

// ---------- CONFIG ----------
const char* ssid     = "cybarry";
const char* password = "cybarryinc";

const char* SERVER_RECOGNIZE = "http://192.168.0.123:5000/api/recognize";
const char* SERVER_HEALTH    = "http://192.168.0.123:5000/api/health";
const char* API_KEY          = "cybarry"; // must match server

// Door controller (ESP32S) unlock endpoint (adjust IP/path to your door node)
const char* DOOR_CONTROLLER_URL = "http://192.168.0.184:80/api/unlock"; // change to your ESP32S IP/path
// If your door node uses POST JSON: {"action":"unlock","duration":10000}
const uint32_t UNLOCK_DURATION_MS = 10000; // passed to door node

// pins
#define RELAY_PIN 2 // if you want the CAM to directly toggle a pin, otherwise used for status LED

// capture config
const uint32_t CAPTURE_INTERVAL_MS = 1500;
const uint8_t CAPTURE_RETRIES = 3;

uint32_t lastCapture = 0;

void connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  Serial.printf("Connecting to WiFi '%s' ...\n", ssid);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  uint8_t tries = 0;
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (++tries > 40) {
      Serial.println("\nWiFi retry...");
      WiFi.disconnect(true);
      delay(1000);
      WiFi.begin(ssid, password);
      tries = 0;
    }
  }
  Serial.printf("\nWiFi connected. IP: %s\n", WiFi.localIP().toString().c_str());
}

bool initCamera() {
  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0       = Y2_GPIO_NUM;
  config.pin_d1       = Y3_GPIO_NUM;
  config.pin_d2       = Y4_GPIO_NUM;
  config.pin_d3       = Y5_GPIO_NUM;
  config.pin_d4       = Y6_GPIO_NUM;
  config.pin_d5       = Y7_GPIO_NUM;
  config.pin_d6       = Y8_GPIO_NUM;
  config.pin_d7       = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sscb_sda = SIOD_GPIO_NUM;
  config.pin_sscb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    config.frame_size   = FRAMESIZE_QVGA;
    config.jpeg_quality = 10;
    config.fb_count     = 2;
  } else {
    config.frame_size   = FRAMESIZE_QVGA;
    config.jpeg_quality = 12;
    config.fb_count     = 1;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed: 0x%x\n", err);
    return false;
  }
  Serial.println("Camera initialized.");
  return true;
}

// POST image buffer to server /api/recognize
bool postFrameToServer(const uint8_t *buf, size_t len, String &response) {
  if (WiFi.status() != WL_CONNECTED) {
    connectWiFi();
    if (WiFi.status() != WL_CONNECTED) return false;
  }

  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, SERVER_RECOGNIZE)) {
    Serial.println("HTTP begin failed (recognize)");
    return false;
  }

  http.addHeader("Content-Type", "image/jpeg");
  http.addHeader("X-API-Key", API_KEY);

  int code = http.POST((uint8_t*)buf, len); // cast away const (safe)
  if (code > 0) {
    response = http.getString();
    http.end();
    return (code == 200);
  } else {
    Serial.printf("Error in POST: %d\n", code);
    http.end();
    return false;
  }
}

// Call door controller to unlock (HTTP POST)
bool sendUnlockToDoorController(const char* url, const char* api_key, uint32_t duration_ms) {
  if (WiFi.status() != WL_CONNECTED) {
    connectWiFi();
    if (WiFi.status() != WL_CONNECTED) return false;
  }
  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, String(url))) {
    Serial.println("HTTP begin failed (door controller)");
    return false;
  }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-API-Key", API_KEY); // can be same or separate

  String body = "{\"action\":\"unlock\",\"duration\":" + String(duration_ms) + "}";
  int code = http.POST(body);
  if (code > 0) {
    String resp = http.getString();
    Serial.printf("Door controller %d: %s\n", code, resp.c_str());
    http.end();
    return (code == 200);
  } else {
    Serial.printf("Door POST failed: %d\n", code);
    http.end();
    return false;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, LOW);

  connectWiFi();

  if (!initCamera()) {
    Serial.println("Restarting in 5s due to camera fail...");
    delay(5000);
    ESP.restart();
  }

  // ping health endpoint (optional)
  WiFiClient client;
  HTTPClient http;
  if (http.begin(client, SERVER_HEALTH)) {
    http.addHeader("X-API-Key", API_KEY);
    int code = http.GET();
    Serial.printf("Server health: %d\n", code);
    http.end();
  } else {
    Serial.println("Health check: HTTP begin failed");
  }

  Serial.println("FaceAccessPro ready");
}

void loop() {
  if (millis() - lastCapture < CAPTURE_INTERVAL_MS) return;
  lastCapture = millis();

  // Capture with retries
  camera_fb_t* fb = nullptr;
  for (uint8_t i = 0; i < CAPTURE_RETRIES; i++) {
    fb = esp_camera_fb_get();
    if (fb) break;
    Serial.println("Capture failed, retrying...");
    delay(250);
  }
  if (!fb) {
    Serial.println("No frame captured");
    return;
  }

  String serverResp;
  bool ok = postFrameToServer(fb->buf, fb->len, serverResp);
  esp_camera_fb_return(fb);

  if (!ok) {
    Serial.println("Recognition request failed.");
    Serial.println(serverResp);
    return;
  }

  Serial.printf("Server: %s\n", serverResp.c_str());
  // If server granted, we expect JSON containing "status":"granted"
  if (serverResp.indexOf("\"granted\"") >= 0) {
    Serial.println("Face Access GRANTED → Sending unlock to door controller...");
    bool unlocked = sendUnlockToDoorController(DOOR_CONTROLLER_URL, API_KEY, UNLOCK_DURATION_MS);
    if (unlocked) {
      Serial.println("Door controller acknowledged unlock");
      // optional local feedback
      digitalWrite(RELAY_PIN, HIGH);
      delay(200);
      digitalWrite(RELAY_PIN, LOW);
    } else {
      Serial.println("Failed to notify door controller");
    }
  } else {
    Serial.println("Face Access DENIED or no grant");
  }
}
