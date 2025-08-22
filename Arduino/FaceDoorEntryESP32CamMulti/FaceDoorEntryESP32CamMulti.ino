/* FaceDoorEntryESP32Cam_Multimodal.ino
   Modified from user's original file to add RFID messages handling
   and multimodal authentication (face + rfid).
   NOTE: keep your original includes and face modules.
*/

#include <ArduinoWebsockets.h>
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_camera.h"
#include "camera_index.h"
#include "Arduino.h"
#include "fd_forward.h"
#include "fr_forward.h"
#include "fr_flash.h"

using namespace websockets;
WebsocketsServer socket_server;

const char* ssid = "cybarry";
const char* password = "cybarryinc";

#define ENROLL_CONFIRM_TIMES 5
#define FACE_ID_SAVE_NUMBER 7

// Select camera model
#define CAMERA_MODEL_AI_THINKER
#include "camera_pins.h"

camera_fb_t * fb = NULL;

long current_millis;
long last_detected_millis = 0;

#define relay_pin 2 // pin used to control relay
unsigned long door_opened_millis = 0;
long DOOR_OPEN_MS = 5000;           // open lock for ... milliseconds

// Multimodal auth timing
unsigned long face_last_seen = 0;
unsigned long rfid_last_seen = 0;
bool face_ok = false;
bool rfid_ok = false;
const unsigned long AUTH_WINDOW_MS = 5000; // both recognitions must be within this window

// RFID authorized list - add your tag UIDs here (strings). You can also add runtime via websocket "addtag:<UID>"
#define MAX_AUTH_TAGS 20
String authorizedTags[MAX_AUTH_TAGS];
int authorizedTagCount = 0;

void addAuthorizedTag(const String &uid) {
  if (authorizedTagCount >= MAX_AUTH_TAGS) return;
  // avoid duplicates
  for (int i=0;i<authorizedTagCount;i++){
    if (authorizedTags[i] == uid) return;
  }
  authorizedTags[authorizedTagCount++] = uid;
  Serial.print("Authorized tag added: "); Serial.println(uid);
}

bool isTagAuthorized(const String &uid) {
  for (int i=0;i<authorizedTagCount;i++){
    if (authorizedTags[i] == uid) return true;
  }
  return false;
}

void app_facenet_main();
void app_httpserver_init();

typedef struct
{
  uint8_t *image;
  box_array_t *net_boxes;
  dl_matrix3d_t *face_id;
} http_img_process_result;

static inline mtmn_config_t app_mtmn_config()
{
  mtmn_config_t mtmn_config = {0};
  mtmn_config.type = FAST;
  mtmn_config.min_face = 80;
  mtmn_config.pyramid = 0.707;
  mtmn_config.pyramid_times = 4;
  mtmn_config.p_threshold.score = 0.6;
  mtmn_config.p_threshold.nms = 0.7;
  mtmn_config.p_threshold.candidate_number = 20;
  mtmn_config.r_threshold.score = 0.7;
  mtmn_config.r_threshold.nms = 0.7;
  mtmn_config.r_threshold.candidate_number = 10;
  mtmn_config.o_threshold.score = 0.7;
  mtmn_config.o_threshold.nms = 0.7;
  mtmn_config.o_threshold.candidate_number = 1;
  return mtmn_config;
}
mtmn_config_t mtmn_config = app_mtmn_config();

face_id_name_list st_face_list;
static dl_matrix3du_t *aligned_face = NULL;

httpd_handle_t camera_httpd = NULL;

typedef enum
{
  START_STREAM,
  START_DETECT,
  SHOW_FACES,
  START_RECOGNITION,
  START_ENROLL,
  ENROLL_COMPLETE,
  DELETE_ALL,
} en_fsm_state;
en_fsm_state g_state;

typedef struct
{
  char enroll_name[ENROLL_NAME_LEN];
} httpd_resp_value;

httpd_resp_value st_name;

void setup() {
  Serial.begin(115200);
  delay(2000);
  Serial.setDebugOutput(true);
  Serial.println();

  // Initialize relay (active HIGH to unlock)
  pinMode(relay_pin, OUTPUT);
  digitalWrite(relay_pin, LOW);

  // Example: add one authorized tag at compile time (replace with your own UID)
  addAuthorizedTag("DE:AD:BE:EF"); // example placeholder; replace with real UID from RC522 reader output

  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sscb_sda = SIOD_GPIO_NUM;
  config.pin_sscb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    config.frame_size = FRAMESIZE_UXGA;
    config.jpeg_quality = 10;
    config.fb_count = 2;
  } else {
    config.frame_size = FRAMESIZE_SVGA;
    config.jpeg_quality = 12;
    config.fb_count = 1;
  }

#if defined(CAMERA_MODEL_ESP_EYE)
  pinMode(13, INPUT_PULLUP);
  pinMode(14, INPUT_PULLUP);
#endif

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed with error 0x%x\n", err);
    // we continue but camera won't work
  } else {
    sensor_t * s = esp_camera_sensor_get();
    s->set_framesize(s, FRAMESIZE_QVGA);
  }

  Serial.println("Connecting to WiFi...");
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("");
  Serial.print("WiFi connected. IP: ");
  Serial.println(WiFi.localIP());

  app_httpserver_init();
  app_facenet_main();
  socket_server.listen(82);
  Serial.println("Websocket server listening on port 82");
}

static esp_err_t index_handler(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  return httpd_resp_send(req, (const char *)index_ov2640_html_gz, index_ov2640_html_gz_len);
}

httpd_uri_t index_uri = {
  .uri       = "/",
  .method    = HTTP_GET,
  .handler   = index_handler,
  .user_ctx  = NULL
};

void app_httpserver_init ()
{
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  if (httpd_start(&camera_httpd, &config) == ESP_OK)
    Serial.println("httpd_start");
  {
    httpd_register_uri_handler(camera_httpd, &index_uri);
  }
}

void app_facenet_main()
{
  face_id_name_init(&st_face_list, FACE_ID_SAVE_NUMBER, ENROLL_CONFIRM_TIMES);
  aligned_face = dl_matrix3du_alloc(1, FACE_WIDTH, FACE_HEIGHT, 3);
  read_face_id_from_flash_with_name(&st_face_list);
}

// Enrollment helper (unchanged)
static inline int do_enrollment(face_id_name_list *face_list, dl_matrix3d_t *new_id)
{
  ESP_LOGD(TAG, "START ENROLLING");
  int left_sample_face = enroll_face_id_to_flash_with_name(face_list, new_id, st_name.enroll_name);
  ESP_LOGD(TAG, "Face ID %s Enrollment: Sample %d",
           st_name.enroll_name,
           ENROLL_CONFIRM_TIMES - left_sample_face);
  return left_sample_face;
}

// send face list to any client
static esp_err_t send_face_list(WebsocketsClient &client)
{
  client.send("delete_faces");
  face_id_node *head = st_face_list.head;
  char add_face[64];
  for (int i = 0; i < st_face_list.count; i++)
  {
    sprintf(add_face, "listface:%s", head->id_name);
    client.send(add_face);
    head = head->next;
  }
}

static esp_err_t delete_all_faces(WebsocketsClient &client)
{
  delete_face_all_in_flash_with_name(&st_face_list);
  client.send("delete_faces");
}

// central check: if both face and rfid seen within AUTH_WINDOW_MS, unlock
void check_and_unlock(WebsocketsClient &client) {
  if (face_ok && rfid_ok) {
    unsigned long diff = 0;
    if (face_last_seen >= rfid_last_seen) diff = face_last_seen - rfid_last_seen;
    else diff = rfid_last_seen - face_last_seen;

    if (diff <= AUTH_WINDOW_MS) {
      // unlock door
      if (digitalRead(relay_pin) == LOW) {
        digitalWrite(relay_pin, HIGH); // energise relay - unlock
        Serial.println("Door Unlocked (multimodal success)");
        if (client.available()) client.send("door_open");
        door_opened_millis = millis();
        // reset flags so re-unlock requires new auths
        face_ok = false;
        rfid_ok = false;
      }
    }
  }
}

void handle_message(WebsocketsClient &client, WebsocketsMessage msg)
{
  String d = msg.data();
  // Existing UI messages
  if (d == "stream") {
    g_state = START_STREAM;
    client.send("STREAMING");
  } else if (d == "detect") {
    g_state = START_DETECT;
    client.send("DETECTING");
  } else if (d.startsWith("capture:")) {
    g_state = START_ENROLL;
    char person[FACE_ID_SAVE_NUMBER * ENROLL_NAME_LEN] = {0,};
    d.substring(8).toCharArray(person, sizeof(person));
    memcpy(st_name.enroll_name, person, strlen(person) + 1);
    client.send("CAPTURING");
  } else if (d == "recognise") {
    g_state = START_RECOGNITION;
    client.send("RECOGNISING");
  } else if (d.startsWith("remove:")) {
    char person[ENROLL_NAME_LEN * FACE_ID_SAVE_NUMBER];
    d.substring(7).toCharArray(person, sizeof(person));
    delete_face_id_in_flash_with_name(&st_face_list, person);
    send_face_list(client);
  } else if (d == "delete_all") {
    delete_all_faces(client);
  }

  // NEW: RFID messages from ESP32 Dev board: format "rfid:<UID>"
  else if (d.startsWith("rfid:")) {
    String uid = d.substring(5);
    uid.trim();
    Serial.print("RFID message received: ");
    Serial.println(uid);
    if (isTagAuthorized(uid)) {
      rfid_ok = true;
      rfid_last_seen = millis();
      Serial.println("RFID authorized");
      client.send("RFID_OK");
    } else {
      Serial.println("RFID not authorized");
      client.send("RFID_NOT_AUTH");
    }
    check_and_unlock(client);
  }

  // NEW: add tag command from client "addtag:<UID>"
  else if (d.startsWith("addtag:")) {
    String uid = d.substring(7);
    uid.trim();
    addAuthorizedTag(uid);
    client.send("TAG_ADDED");
  }

  // allow listing tags
  else if (d == "listtags") {
    for (int i=0;i<authorizedTagCount;i++){
      String out = "taglist:" + authorizedTags[i];
      client.send(out);
    }
  }
}

void open_door(WebsocketsClient &client) {
  if (digitalRead(relay_pin) == LOW) {
    digitalWrite(relay_pin, HIGH); //close (energise) relay so door unlocks
    Serial.println("Door Unlocked (manual)");
    client.send("door_open");
    door_opened_millis = millis();
  }
}

void loop() {
  // Accept client (browser or ESP32 Dev board)
  auto client = socket_server.accept();
  if (!client.available()) {
    delay(10);
    return;
  }
  client.onMessage(handle_message);

  dl_matrix3du_t *image_matrix = dl_matrix3du_alloc(1, 320, 240, 3);
  http_img_process_result out_res = {0};
  out_res.image = image_matrix->item;

  send_face_list(client);
  client.send("STREAMING");

  while (client.available()) {
    client.poll();

    // Auto-close door when open for DOOR_OPEN_MS
    if (door_opened_millis != 0 && (millis() - door_opened_millis > DOOR_OPEN_MS)) {
      digitalWrite(relay_pin, LOW);
      Serial.println("Door locked (auto)");
      door_opened_millis = 0;
    }

    fb = esp_camera_fb_get();
    if (!fb) {
      // no frame - skip
      delay(10);
      continue;
    }

    if (g_state == START_DETECT || g_state == START_ENROLL || g_state == START_RECOGNITION)
    {
      out_res.net_boxes = NULL;
      out_res.face_id = NULL;

      fmt2rgb888(fb->buf, fb->len, fb->format, out_res.image);

      out_res.net_boxes = face_detect(image_matrix, &mtmn_config);

      if (out_res.net_boxes)
      {
        if (align_face(out_res.net_boxes, image_matrix, aligned_face) == ESP_OK)
        {

          out_res.face_id = get_face_id(aligned_face);
          last_detected_millis = millis();

          if (g_state == START_DETECT) {
            client.send("FACE DETECTED");
          }

          if (g_state == START_ENROLL)
          {
            int left_sample_face = do_enrollment(&st_face_list, out_res.face_id);
            char enrolling_message[64];
            sprintf(enrolling_message, "SAMPLE NUMBER %d FOR %s", ENROLL_CONFIRM_TIMES - left_sample_face, st_name.enroll_name);
            client.send(enrolling_message);
            if (left_sample_face == 0)
            {
              ESP_LOGI(TAG, "Enrolled Face ID: %s", st_face_list.tail->id_name);
              g_state = START_STREAM;
              char captured_message[64];
              sprintf(captured_message, "FACE CAPTURED FOR %s", st_face_list.tail->id_name);
              client.send(captured_message);
              send_face_list(client);
            }
          }

          if (g_state == START_RECOGNITION  && (st_face_list.count > 0))
          {
            face_id_node *f = recognize_face_with_name(&st_face_list, out_res.face_id);
            if (f)
            {
              char recognised_message[64];
              sprintf(recognised_message, "FACE SEEN: %s", f->id_name);
              client.send(recognised_message);
              // record face ok and timestamp then try to multimodal unlock
              face_ok = true;
              face_last_seen = millis();
              check_and_unlock(client);
            }
            else
            {
              client.send("FACE NOT RECOGNISED");
            }
          }
          dl_matrix3d_free(out_res.face_id);
        }
      }
      else
      {
        if (g_state != START_DETECT) {
          client.send("NO FACE DETECTED");
        }
      }

      if (g_state == START_DETECT && millis() - last_detected_millis > 500) {
        client.send("DETECTING");
      }

    } // end face detection block

    client.sendBinary((const char *)fb->buf, fb->len);
    esp_camera_fb_return(fb);
    fb = NULL;
  }

  // free temporary buffers
  if (image_matrix) dl_matrix3du_free(image_matrix);
}
