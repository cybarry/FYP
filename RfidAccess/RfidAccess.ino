// RFIDAccess.ino  (ESP32 DevKit + RC522 + Servo)
// Features: offline allow-list, SPIFFS log queue, periodic sync, /unlock endpoint.

#include <WiFi.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <SPI.h>
#include <MFRC522.h>
#include <ESP32Servo.h>
#include <FS.h>
#include <SPIFFS.h>
#include <ArduinoJson.h>

// ---------- CONFIG ----------
const char* WIFI_SSID = "cybarry";
const char* WIFI_PASS = "cybarryinc";
const char* SERVER    = "http://192.168.0.123:5000";  // Flask server
const char* API_KEY   = "cybarry";                    // must match app.py

// Sync cadence (ms)
const uint32_t SYNC_PERIOD = 30000;

// Servo fail-secure (locked at boot)
#define SERVO_PIN 13
#define SERVO_LOCK_ANGLE   0
#define SERVO_UNLOCK_ANGLE 90
#define UNLOCK_MS 10000

// RC522 pins (ESP32 DevKit)
#define SS_PIN   5   // SDA
#define RST_PIN  22
#define SPI_SCK  18
#define SPI_MISO 19
#define SPI_MOSI 23

MFRC522 mfrc522(SS_PIN, RST_PIN);
Servo doorServo;

bool doorUnlocked = false;
uint32_t unlockStart = 0;
uint32_t lastSync = 0;

WebServer server(80);

// Files
#define UID_FILE   "/allowed_uids.json"
#define QUEUE_FILE "/rfid_queue.jsonl"

// ---------- Helpers ----------
String uidToString(MFRC522::Uid *uid) {
  String s;
  for (byte i=0; i<uid->size; i++) {
    if (uid->uidByte[i] < 0x10) s += "0";
    s += String(uid->uidByte[i], HEX);
    if (i+1 < uid->size) s += ":";
  }
  s.toUpperCase();
  return s;
}

void lockDoor() {
  doorServo.write(SERVO_LOCK_ANGLE);
  doorUnlocked = false;
  Serial.println("Door LOCKED (servo).");
}

void unlockDoor() {
  doorServo.write(SERVO_UNLOCK_ANGLE);
  doorUnlocked = true;
  unlockStart = millis();
  Serial.println("Door UNLOCKED (servo).");
}

void checkAutoRelock() {
  if (doorUnlocked && (millis() - unlockStart >= UNLOCK_MS)) {
    lockDoor();
  }
}

// ---------- SPIFFS ----------
void ensureFiles() {
  if (!SPIFFS.exists(UID_FILE)) {
    File f = SPIFFS.open(UID_FILE, FILE_WRITE);
    if (f) { f.print("{\"uids\":[]}"); f.close(); }
  }
  if (!SPIFFS.exists(QUEUE_FILE)) {
    File f = SPIFFS.open(QUEUE_FILE, FILE_WRITE);
    if (f) f.close();
  }
}

bool isUIDAllowedOffline(const String& uid) {
  File f = SPIFFS.open(UID_FILE, FILE_READ);
  if (!f) return false;

  StaticJsonDocument<4096> doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) return false;
  JsonArray arr = doc["uids"].as<JsonArray>();
  for (JsonVariant v : arr) {
    String s = v.as<String>();
    s.toUpperCase();
    if (s == uid) return true;
  }
  return false;
}

void updateUIDAllowListFromServer() {
  if (WiFi.status() != WL_CONNECTED) return;
  WiFiClient client; HTTPClient http;
  String url = String(SERVER) + "/api/sync_uids";
  if (!http.begin(client, url)) return;
  http.addHeader("X-API-Key", API_KEY);

  int code = http.GET();
  if (code == 200) {
    String body = http.getString();
    // Simple validate and save
    File f = SPIFFS.open(UID_FILE, FILE_WRITE);
    if (f) { f.print(body); f.close(); }
    Serial.println("[sync] allow-list updated");
  } else {
    Serial.printf("[sync] /api/sync_uids err %d\n", code);
  }
  http.end();
}

// Each line is JSON: {"uid":"..","status":"granted_offline|denied_offline","ts":"..."}
// Safer: append-only; truncate on successful sync.
void appendQueue(const String& lineJson) {
  File f = SPIFFS.open(QUEUE_FILE, FILE_APPEND);
  if (!f) return;
  f.println(lineJson);
  f.close();
}

void trySyncQueueToServer() {
  if (WiFi.status() != WL_CONNECTED) return;

  // Read all lines
  File f = SPIFFS.open(QUEUE_FILE, FILE_READ);
  if (!f) return;

  DynamicJsonDocument payload(16384);
  payload["logs"] = JsonArray();
  JsonArray arr = payload["logs"].as<JsonArray>();

  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;

    DynamicJsonDocument entry(512);
    DeserializationError err = deserializeJson(entry, line);
    if (err) continue;

    arr.add(entry.as<JsonVariant>());
  }
  f.close();

  if (arr.size() == 0) return;

  // POST to /api/logsync
  WiFiClient client; HTTPClient http;
  String url = String(SERVER) + "/api/logsync";
  if (!http.begin(client, url)) return;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-API-Key", API_KEY);

  String body; serializeJson(payload, body);
  int code = http.POST(body);
  if (code == 200) {
    // Clear file on success
    File cf = SPIFFS.open(QUEUE_FILE, FILE_WRITE);
    if (cf) cf.close();
    Serial.printf("[sync] pushed %d offline logs\n", arr.size());
  } else {
    Serial.printf("[sync] /api/logsync err %d\n", code);
  }
  http.end();
}

// ---------- Online verification ----------
bool verifyOnlineAndLog(const String& uid, bool &granted) {
  granted = false;
  if (WiFi.status() != WL_CONNECTED) return false;

  WiFiClient client; HTTPClient http;
  String url = String(SERVER) + "/api/rfid";
  if (!http.begin(client, url)) return false;

  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-API-Key", API_KEY);

  String body = String("{\"uid\":\"") + uid + "\"}";
  int code = http.POST(body);
  if (code <= 0) { http.end(); return false; }

  String resp = http.getString();
  http.end();
  granted = (code == 200 && resp.indexOf("\"granted\"") >= 0);
  return true;
}

// ---------- Tiny web server on ESP32S (/unlock) ----------
void handleUnlock() {
  String key = server.header("X-API-Key");
  if (key != String(API_KEY)) {
    server.send(403, "application/json", "{\"ok\":false,\"reason\":\"bad_key\"}");
    return;
  }
  if (!doorUnlocked) unlockDoor();
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleHealth() {
  server.send(200, "application/json", "{\"ok\":true}");
}

// ---------- Setup / Loop ----------
void setup() {
  Serial.begin(115200);
  Serial.println("Booting RFID/Servo node...");
  if (!SPIFFS.begin(true)) {
    Serial.println("SPIFFS mount failed");
  }
  ensureFiles();

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.printf("Connecting to %s ...\n", WIFI_SSID);
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); }
  Serial.printf("\nWiFi connected. IP: %s\n", WiFi.localIP().toString().c_str());

  SPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI, SS_PIN);
  mfrc522.PCD_Init();
  delay(50);
  byte v = mfrc522.PCD_ReadRegister(mfrc522.VersionReg);
  Serial.printf("MFRC522 Version: 0x%02X\n", v);

  doorServo.attach(SERVO_PIN);
  lockDoor();  // fail-secure default

  // Web server endpoints
  server.on("/unlock", HTTP_POST, handleUnlock);
  server.on("/health", HTTP_GET, handleHealth);
  server.begin();

  // Initial sync of allow-list
  updateUIDAllowListFromServer();
  trySyncQueueToServer();
  lastSync = millis();
}

void loop() {
  server.handleClient();
  checkAutoRelock();

  // Periodic sync
  if (millis() - lastSync > SYNC_PERIOD) {
    updateUIDAllowListFromServer();
    trySyncQueueToServer();
    lastSync = millis();
  }

  if (!mfrc522.PICC_IsNewCardPresent()) { delay(20); return; }
  if (!mfrc522.PICC_ReadCardSerial())   { delay(20); return; }

  String uid = uidToString(&mfrc522.uid);
  Serial.printf("Card: %s\n", uid.c_str());

  bool granted = false;
  bool onlineOK = verifyOnlineAndLog(uid, granted);

  String ts;
  {
    time_t now = time(nullptr);
    struct tm *t = localtime(&now);
    char buf[20]; // YYYY-MM-DD HH:MM:SS
    if (t) { strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", t); ts = String(buf); }
    else   { ts = "1970-01-01 00:00:00"; }
  }

  if (onlineOK) {
    // Log was handled by server; also store a light local record for resilience
    String line = String("{\"uid\":\"") + uid + "\",\"status\":\"" + (granted?"granted_rfid":"denied_rfid") + "\",\"ts\":\"" + ts + "\",\"source\":\"rfid\"}";
    appendQueue(line);
  } else {
    // Offline decision using local allow-list
    granted = isUIDAllowedOffline(uid);
    String line = String("{\"uid\":\"") + uid + "\",\"status\":\"" + (granted?"granted_rfid_offline":"denied_rfid_offline") + "\",\"ts\":\"" + ts + "\",\"source\":\"rfid\"}";
    appendQueue(line);
  }

  if (granted && !doorUnlocked) unlockDoor();

  mfrc522.PICC_HaltA();
  mfrc522.PCD_StopCrypto1();
  delay(400);
}
