#include <ArduinoWebsockets.h>
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_camera.h"
#include "camera_index.h"
#include "Arduino.h"
#include "fd_forward.h"
#include "fr_forward.h"
#include "fr_flash.h"

const char* ssid = "cybarry";
const char* password = "cybarryinc";

#define ENROLL_CONFIRM_TIMES 5
#define FACE_ID_SAVE_NUMBER 7

// Select camera model
#define CAMERA_MODEL_AI_THINKER
#include "camera_pins.h"

using namespace websockets;
WebsocketsServer socket_server;

camera_fb_t * fb = NULL;

long current_millis;
long last_detected_millis = 0;

#define relay_pin 2 // pin 12 can also be used
unsigned long door_opened_millis = 0;
long interval = 5000;           // open lock for ... milliseconds
bool face_recognised = false;

// Web server for face data storage
WebsocketsClient dataClient;
const char* dataServerHost = "192.168.0.123"; // Change to your computer's IP
const uint16_t dataServerPort = 8080; // Port for face data server
bool connectedToDataServer = false;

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

void connectToDataServer() {
  if (dataServerHost && strlen(dataServerHost) > 0) {
    Serial.printf("Attempting to connect to data server at %s:%d\n", dataServerHost, dataServerPort);
    connectedToDataServer = dataClient.connect(dataServerHost, dataServerPort, "/");
    
    if (connectedToDataServer) {
      Serial.println("Connected to face data server!");
      // Request face data from server
      dataClient.send("get_faces");
    } else {
      Serial.println("Failed to connect to face data server!");
    }
  }
}

void setup() {
  Serial.begin(115200);
  Serial.setDebugOutput(true);
  Serial.println();

  digitalWrite(relay_pin, LOW);
  pinMode(relay_pin, OUTPUT);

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
  //init with high specs to pre-allocate larger buffers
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

  // camera init
  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed with error 0x%x", err);
    return;
  }

  sensor_t * s = esp_camera_sensor_get();
  s->set_framesize(s, FRAMESIZE_QVGA);

#if defined(CAMERA_MODEL_M5STACK_WIDE)
  s->set_vflip(s, 1);
  s->set_hmirror(s, 1);
#endif

  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("");
  Serial.println("WiFi connected");

  app_httpserver_init();
  app_facenet_main();
  socket_server.listen(82);
  
  // Connect to data server
  connectToDataServer();

  Serial.print("Camera Ready! Use 'http://");
  Serial.print(WiFi.localIP());
  Serial.println("' to connect");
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
  
  // Don't read from flash anymore since we're storing on computer
  // read_face_id_from_flash_with_name(&st_face_list);
}

static int enrollment_samples[FACE_ID_SAVE_NUMBER] = {0}; // Track samples per user
static int current_sample_count = 0;

static inline int do_enrollment(face_id_name_list *face_list, dl_matrix3d_t *new_id)
{
  ESP_LOGD(TAG, "START ENROLLING");
  
  // Initialize sample count if this is the first sample
  if (current_sample_count == 0) {
    for (int i = 0; i < FACE_ID_SAVE_NUMBER; i++) {
      enrollment_samples[i] = 0;
    }
  }
  
  // Send face data to computer instead of storing in flash
  if (connectedToDataServer) {
    // Convert face ID to string for transmission
    String faceData = "enroll:";
    faceData += st_name.enroll_name;
    faceData += ":";
    faceData += String(current_sample_count); // Add sample number
    faceData += ":";
    
    // Convert the face ID data to a string representation
    for (int i = 0; i < new_id->n; i++) {
      for (int j = 0; j < new_id->c; j++) {
        for (int k = 0; k < new_id->h; k++) {
          for (int l = 0; l < new_id->w; l++) {
            float value = new_id->item[i * new_id->c * new_id->h * new_id->w + 
                                      j * new_id->h * new_id->w + 
                                      k * new_id->w + l];
            faceData += String(value, 6); // 6 decimal places
            faceData += ",";
          }
        }
      }
    }
    
    dataClient.send(faceData);
  }
  
  current_sample_count++;
  int left_sample_face = ENROLL_CONFIRM_TIMES - current_sample_count;
  
  ESP_LOGD(TAG, "Face ID %s Enrollment: Sample %d",
           st_name.enroll_name,
           ENROLL_CONFIRM_TIMES - left_sample_face);
           
  // Reset counter if enrollment is complete
  if (left_sample_face == 0) {
    current_sample_count = 0;
  }
  
  return left_sample_face;
}

static esp_err_t send_face_list(WebsocketsClient &client)
{
  client.send("delete_faces"); // tell browser to delete all faces
  
  // Request face list from data server
  if (connectedToDataServer) {
    dataClient.send("get_faces");
  }
}

static void process_data_server_message(String message) {
  if (message.startsWith("face:")) {
    // Format: face:name:data
    int firstColon = message.indexOf(':');
    int secondColon = message.indexOf(':', firstColon + 1);
    
    if (firstColon != -1 && secondColon != -1) {
      String name = message.substring(firstColon + 1, secondColon);
      String data = message.substring(secondColon + 1);
      
      // Add to local face list (simplified - in a real implementation, 
      // you'd parse the face data and add it to your recognition system)
      Serial.printf("Received face data for: %s\n", name.c_str());
    }
  } else if (message == "faces_cleared") {
    Serial.println("All faces deleted on server");
  }
}

static esp_err_t delete_all_faces(WebsocketsClient &client)
{
  // Send delete command to data server instead of flash
  if (connectedToDataServer) {
    dataClient.send("delete_all");
  }
  
  client.send("delete_faces");
}

void handle_message(WebsocketsClient &client, WebsocketsMessage msg)
{
  if (msg.data() == "stream") {
    g_state = START_STREAM;
    client.send("STREAMING");
  }
  if (msg.data() == "detect") {
    g_state = START_DETECT;
    client.send("DETECTING");
  }
  if (msg.data().substring(0, 8) == "capture:") {
    g_state = START_ENROLL;
    char person[FACE_ID_SAVE_NUMBER * ENROLL_NAME_LEN] = {0,};
    msg.data().substring(8).toCharArray(person, sizeof(person));
    memcpy(st_name.enroll_name, person, strlen(person) + 1);
    client.send("CAPTURING");
  }
  if (msg.data() == "recognise") {
    g_state = START_RECOGNITION;
    client.send("RECOGNISING");
  }
  if (msg.data().substring(0, 7) == "remove:") {
    char person[ENROLL_NAME_LEN * FACE_ID_SAVE_NUMBER];
    msg.data().substring(7).toCharArray(person, sizeof(person));
    
    // Send remove command to data server
    if (connectedToDataServer) {
      String removeCmd = "remove:";
      removeCmd += person;
      dataClient.send(removeCmd);
    }
    
    send_face_list(client); // reset faces in the browser
  }
  if (msg.data() == "delete_all") {
    delete_all_faces(client);
  }
}

void open_door(WebsocketsClient &client) {
  if (digitalRead(relay_pin) == LOW) {
    digitalWrite(relay_pin, HIGH); //close (energise) relay so door unlocks
    Serial.println("Door Unlocked");
    client.send("door_open");
    door_opened_millis = millis(); // time relay closed and door opened
  }
}

void loop() {
  // Check data server connection
  if (!connectedToDataServer && WiFi.status() == WL_CONNECTED) {
    connectToDataServer();
  }
  
  // Poll data server for messages
  if (connectedToDataServer) {
    dataClient.poll();
    if (dataClient.available()) {
      auto message = dataClient.readBlocking();
      process_data_server_message(message.data());
    }
  }
  
  auto client = socket_server.accept();
  client.onMessage(handle_message);
  dl_matrix3du_t *image_matrix = dl_matrix3du_alloc(1, 320, 240, 3);
  http_img_process_result out_res = {0};
  out_res.image = image_matrix->item;

  send_face_list(client);
  client.send("STREAMING");

  while (client.available()) {
    client.poll();

    if (millis() - interval > door_opened_millis) { // current time - face recognised time > 5 secs
      digitalWrite(relay_pin, LOW); //open relay
    }

    fb = esp_camera_fb_get();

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
              ESP_LOGI(TAG, "Enrolled Face ID: %s", st_name.enroll_name);
              g_state = START_STREAM;
              char captured_message[64];
              sprintf(captured_message, "FACE CAPTURED FOR %s", st_name.enroll_name);
              client.send(captured_message);
              send_face_list(client);
            }
            else
            {
              // Ask user to reposition for next sample
              client.send("NEXT_SAMPLE_PLEASE");
            }
          }

          if (g_state == START_RECOGNITION)
          {
            // For recognition, we'd need to get all faces from the server
            // and compare with the detected face
            // This is a simplified version - in a real implementation,
            // you'd request face data from the server and perform comparison
            
            if (connectedToDataServer) {
              // Send face for recognition
              String recognizeCmd = "recognize:";
              
              // Convert the face ID data to a string representation
              for (int i = 0; i < out_res.face_id->n; i++) {
                for (int j = 0; j < out_res.face_id->c; j++) {
                  for (int k = 0; k < out_res.face_id->h; k++) {
                    for (int l = 0; l < out_res.face_id->w; l++) {
                      float value = out_res.face_id->item[i * out_res.face_id->c * out_res.face_id->h * out_res.face_id->w + 
                                                        j * out_res.face_id->h * out_res.face_id->w + 
                                                        k * out_res.face_id->w + l];
                      recognizeCmd += String(value, 6); // 6 decimal places
                      recognizeCmd += ",";
                    }
                  }
                }
              }
              
              dataClient.send(recognizeCmd);
            } else {
              client.send("DATA SERVER NOT CONNECTED");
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

      if (g_state == START_DETECT && millis() - last_detected_millis > 500) { // Detecting but no face detected
        client.send("DETECTING");
      }

    }

    client.sendBinary((const char *)fb->buf, fb->len);

    esp_camera_fb_return(fb);
    fb = NULL;
  }
  
  // Free the image matrix
  dl_matrix3du_free(image_matrix);
}