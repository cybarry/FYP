#include <WiFi.h>
#include <HTTPClient.h>
#include <SPI.h>
#include <MFRC522.h>
#include <EEPROM.h>
//#include <Servo.h>
#include <ESP32Servo.h>
#include <ArduinoJson.h>

#define EEPROM_SIZE 4096
#define MAX_UIDS    50
#define UID_LEN     16
#define LOG_START   (MAX_UIDS * UID_LEN) // start of logs

const char* WIFI_SSID = "cybarry";
const char* WIFI_PASS = "cybarryinc";
const char* SERVER    = "http://192.168.0.123:5000";
const char* API_KEY   = "cybarry";

// RC522 pins
#define SS_PIN   5
#define RST_PIN  22
#define SPI_SCK  18
#define SPI_MISO 19
#define SPI_MOSI 23
MFRC522 mfrc522(SS_PIN, RST_PIN);

// Servo
#define SERVO_PIN 13
Servo doorServo;
bool doorUnlocked = false;
uint32_t unlockStart = 0;
#define UNLOCK_TIME 10000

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

void unlockDoor() {
  doorServo.write(90); // unlock
  doorUnlocked = true;
  unlockStart = millis();
  Serial.println("Door UNLOCKED.");
}

void checkLock() {
  if (doorUnlocked && (millis() - unlockStart > UNLOCK_TIME)) {
    doorServo.write(0); // lock
    doorUnlocked = false;
    Serial.println("Door LOCKED.");
  }
}

// ---------- EEPROM UID storage ----------
void saveUID(const String& uid, int index) {
  int addr = index * UID_LEN;
  for (int i=0; i<UID_LEN; i++) {
    EEPROM.write(addr+i, (i < uid.length()) ? uid[i] : 0);
  }
  EEPROM.commit();
}

String readUID(int index) {
  int addr = index * UID_LEN;
  char buf[UID_LEN+1];
  for (int i=0; i<UID_LEN; i++) buf[i] = EEPROM.read(addr+i);
  buf[UID_LEN] = 0;
  return String(buf);
}

bool isUIDAllowed(const String& uid) {
  for (int i=0; i<MAX_UIDS; i++) {
    String stored = readUID(i);
    if (stored.length() > 0 && stored == uid) return true;
  }
  return false;
}

// ---------- Logs ----------
struct LogEntry {
  char data[64];
};
int logPtr = 0;

void saveLog(const String& entry) {
  int addr = LOG_START + (logPtr * sizeof(LogEntry));
  for (int i=0; i<64; i++) EEPROM.write(addr+i, (i<entry.length())?entry[i]:0);
  logPtr = (logPtr+1) % 50;
  EEPROM.commit();
}

// ---------- Server ----------
bool postUID(const String& uid) {
  WiFiClient client;
  HTTPClient http;
  String url = String(SERVER) + "/api/rfid";
  if (!http.begin(client, url)) return false;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-API-Key", API_KEY);

  String body = String("{\"uid\":\"") + uid + "\"}";
  int code = http.POST(body);
  if (code <= 0) { http.end(); return false; }

  String resp = http.getString();
  http.end();
  return (code == 200 && resp.indexOf("\"granted\"") >= 0);
}

// Push offline logs
void syncLogs() {
  WiFiClient client;
  HTTPClient http;
  String url = String(SERVER) + "/api/logsync";
  if (!http.begin(client, url)) return;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-API-Key", API_KEY);

  String json = "{\"logs\":[";
  for (int i=0; i<logPtr; i++) {
    int addr = LOG_START + (i * sizeof(LogEntry));
    char buf[64]; for (int j=0; j<64; j++) buf[j]=EEPROM.read(addr+j);
    if (strlen(buf) > 0) {
      if (i > 0) json += ",";
      json += "{\"uid\":\"" + String(buf) + "\",\"status\":\"synced\",\"ts\":\"" + String(millis()) + "\"}";
    }
  }
  json += "]}";
  http.POST(json);
  http.end();
}

// Pull allowed UIDs
void syncUIDs() {
  WiFiClient client;
  HTTPClient http;
  String url = String(SERVER) + "/api/sync_uids";
  if (!http.begin(client, url)) return;
  http.addHeader("X-API-Key", API_KEY);

  int code = http.GET();
  if (code == 200) {
    String payload = http.getString();
    DynamicJsonDocument doc(2048);
    deserializeJson(doc, payload);
    JsonArray arr = doc["uids"];
    int idx=0;
    for (JsonVariant v : arr) {
      if (idx < MAX_UIDS) saveUID(String((const char*)v.as<const char*>()), idx++);
    }
  }
  http.end();
}

// ---------- Setup ----------
void setup() {
  Serial.begin(115200);
  EEPROM.begin(EEPROM_SIZE);

  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); }
  Serial.println("WiFi OK");

  SPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI, SS_PIN);
  mfrc522.PCD_Init();

  doorServo.attach(SERVO_PIN);
  doorServo.write(0); // locked

  syncUIDs();
}

// ---------- Loop ----------
unsigned long lastSync = 0;
void loop() {
  checkLock();

  if (WiFi.status() == WL_CONNECTED && millis() - lastSync > 60000) {
    syncLogs();
    syncUIDs();
    lastSync = millis();
  }

  if (!mfrc522.PICC_IsNewCardPresent()) return;
  if (!mfrc522.PICC_ReadCardSerial()) return;

  String uid = uidToString(&mfrc522.uid);
  Serial.printf("Card: %s\n", uid.c_str());

  bool granted = false;
  if (WiFi.status() == WL_CONNECTED) {
    granted = postUID(uid);
    saveLog(uid + (granted ? ":GRANTED" : ":DENIED"));
  } else {
    granted = isUIDAllowed(uid);
    saveLog(uid + (granted ? ":GRANTED(offline)" : ":DENIED(offline)"));
  }

  if (granted && !doorUnlocked) unlockDoor();

  mfrc522.PICC_HaltA();
  delay(500);
}
