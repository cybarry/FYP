#include <WiFi.h>
#include "esp_camera.h"
#include <HTTPClient.h>

// your WiFi details
const char* ssid = "cybarry";
const char* password = "cybarryinc";

// your PC server IP (Kali machine running server.py)
String serverName = "http://192.168.0.123:5000/upload";  

void sendImage(camera_fb_t * fb) {
  if(WiFi.status()== WL_CONNECTED) {
    HTTPClient http;
    http.begin(serverName);

    http.addHeader("Content-Type", "image/jpeg");
    int httpResponseCode = http.POST(fb->buf, fb->len);

    if (httpResponseCode > 0) {
      String response = http.getString();
      Serial.println(response);
    } else {
      Serial.printf("Error code: %d\n", httpResponseCode);
    }
    http.end();
  }
}
