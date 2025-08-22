/* RC522_ESP32_Client.ino
   Reads RC522 and sends tag UID to ESP32-CAM Websocket server as "rfid:<UID>"
*/

#include <WiFi.h>
#include <SPI.h>
#include <MFRC522.h>
#include <ArduinoWebsockets.h>

using namespace websockets;

// === CONFIG - set these before flashing ===
const char* ssid = "cybarry";
const char* password = "cybarryinc";
// set this to the IP address of your ESP32-CAM (printed in Serial of CAM)
const char* cam_ip = "192.168.0.143";
const uint16_t cam_port = 82;

// RC522 pins (change if you want different pins)
#define RST_PIN         22    // RST -> GPIO22
#define SS_PIN          5     // SDA(SS) -> GPIO5

MFRC522 mfrc522(SS_PIN, RST_PIN);  // Create MFRC522 instance

WebsocketsClient client;

void connectWiFi(){
  Serial.print("Connecting to WiFi...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.print("WiFi connected. IP: ");
  Serial.println(WiFi.localIP());
}

void connectWS(){
  String url = String("ws://") + cam_ip + ":" + String(cam_port);
  Serial.print("Connecting to CAM WS: ");
  Serial.println(url);
  while (!client.connect(url)) {
    Serial.println("Failed to connect to CAM, retrying in 2s...");
    delay(2000);
  }
  Serial.println("Connected to CAM WebSocket server");
}

void setup() {
  Serial.begin(115200);
  SPI.begin();      // Init SPI bus
  mfrc522.PCD_Init();
  Serial.println("RC522 init done.");
  connectWiFi();
  connectWS();
}

void loop() {
  // Ensure websocket connected
  if (!client.available()) {
    if (WiFi.status() != WL_CONNECTED) {
      connectWiFi();
    }
    if (!client.connecting()) {
      connectWS();
    }
  }
  // Look for new cards
  if (!mfrc522.PICC_IsNewCardPresent()) {
    delay(50);
    return;
  }
  if (!mfrc522.PICC_ReadCardSerial()) {
    delay(50);
    return;
  }
  // Create UID string (hex bytes separated by :)
  String uidStr = "";
  for (byte i = 0; i < mfrc522.uid.size; i++) {
    if (i > 0) uidStr += ":";
    if (mfrc522.uid.uidByte[i] < 0x10) uidStr += "0";
    uidStr += String(mfrc522.uid.uidByte[i], HEX);
  }
  uidStr.toUpperCase();
  Serial.print("Card UID: ");
  Serial.println(uidStr);

  // Send to CAM
  String payload = "rfid:" + uidStr;
  if (client.available()) {
    client.send(payload);
    Serial.print("Sent to CAM: ");
    Serial.println(payload);
  } else {
    Serial.println("Websocket not available, could not send");
  }

  // optional: wait while card present to avoid re-sending many times
  while (mfrc522.PICC_IsNewCardPresent()) delay(100);
  delay(250);
}
