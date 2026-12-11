#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <esp_camera.h>
#include <esp_http_server.h>
#include <esp_timer.h>
#include <freertos/semphr.h>

#define FLASH_LED_PIN 4

// --- Konfigurasi Wi-Fi & Kamera (AI-Thinker OV2640) ---
#define AP_SSID "SMARTBOX-TEST"
#define AP_PASS "SmartboxTest24"
#define DEFAULT_STA_SSID "YOUR_WIFI_SSID"
#define DEFAULT_STA_PASS "YOUR_WIFI_PASSWORD"

static WebServer web(80);
static httpd_handle_t streamHttpd = nullptr;
static Preferences prefs;
static SemaphoreHandle_t camMutex = nullptr;
static esp_err_t cameraStatus = ESP_FAIL;
static esp_timer_handle_t lampTimer = nullptr;
static bool camMdnsStarted = false;
static bool camRegisteredToEsp = false;
static uint32_t lastCamRegTryMs = 0;

static void lampOff(void*) { digitalWrite(FLASH_LED_PIN, LOW); }

static char serialBuf[160];
static size_t serialLen = 0;

static esp_err_t initCamera() {
  camera_config_t c{};
  c.pin_pwdn = 32;  c.pin_reset = -1; c.pin_xclk = 0;
  c.pin_sccb_sda = 26; c.pin_sccb_scl = 27;
  c.pin_d0 = 5;   c.pin_d1 = 18; c.pin_d2 = 19; c.pin_d3 = 21;
  c.pin_d4 = 36;  c.pin_d5 = 39; c.pin_d6 = 34; c.pin_d7 = 35;
  c.pin_vsync = 25; c.pin_href = 23; c.pin_pclk = 22;
  c.ledc_timer = LEDC_TIMER_0;
  c.ledc_channel = LEDC_CHANNEL_0;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = FRAMESIZE_QVGA;
  c.jpeg_quality = 15;
  c.fb_count = 1;
  c.fb_location = CAMERA_FB_IN_DRAM;

  const esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) return err;

  sensor_t* sensor = esp_camera_sensor_get();
  if (sensor && sensor->id.PID == OV2640_PID) return ESP_OK;

  esp_camera_deinit();
  return ESP_ERR_NOT_SUPPORTED;
}

static bool validJpeg(const camera_fb_t* f) {
  return f && f->format == PIXFORMAT_JPEG && f->len >= 4 &&
         f->buf[0] == 0xff && f->buf[1] == 0xd8 &&
         f->buf[f->len - 2] == 0xff && f->buf[f->len - 1] == 0xd9;
}

static void snapshot() {
  web.sendHeader("Access-Control-Allow-Origin", "*");
  web.sendHeader("Cache-Control", "no-store");
  if (cameraStatus != ESP_OK) {
    char msg[80];
    snprintf(msg, sizeof(msg), "CAM_INIT_FAIL 0x%x", unsigned(cameraStatus));
    web.send(503, "text/plain", msg);
    return;
  }
  if (!camMutex || xSemaphoreTake(camMutex, pdMS_TO_TICKS(1500)) != pdTRUE) {
    web.send(503, "text/plain", "CAM_BUSY");
    return;
  }
  camera_fb_t* frame = esp_camera_fb_get();
  if (validJpeg(frame)) {
    web.setContentLength(frame->len);
    web.send(200, "image/jpeg", "");
    web.client().write(frame->buf, frame->len);
  } else {
    web.send(503, "text/plain", "JPEG_FAIL");
  }
  if (frame) esp_camera_fb_return(frame);
  xSemaphoreGive(camMutex);
}

#define STREAM_BOUNDARY "smartboxframe"
static esp_err_t streamHandler(httpd_req_t* req) {
  if (cameraStatus != ESP_OK) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "CAM_INIT_FAIL");
    return ESP_FAIL;
  }
  httpd_resp_set_type(req, "multipart/x-mixed-replace;boundary=" STREAM_BOUNDARY);
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");

  char partHdr[96];
  while (true) {
    if (xSemaphoreTake(camMutex, pdMS_TO_TICKS(1500)) != pdTRUE) {
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }
    camera_fb_t* frame = esp_camera_fb_get();
    esp_err_t res = ESP_OK;
    if (validJpeg(frame)) {
      int hlen = snprintf(partHdr, sizeof(partHdr),
                          "\r\n--" STREAM_BOUNDARY "\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
                          (unsigned)frame->len);
      res = httpd_resp_send_chunk(req, partHdr, hlen);
      if (res == ESP_OK) {
        res = httpd_resp_send_chunk(req, (const char*)frame->buf, frame->len);
      }
    }
    if (frame) esp_camera_fb_return(frame);
    xSemaphoreGive(camMutex);

    if (res != ESP_OK) break;
    // Beri jeda agar /foto (port 80) tetap bisa mengambil mutex antar-frame
    vTaskDelay(pdMS_TO_TICKS(90));
  }
  return ESP_OK;
}

static void startStreamServer() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = 81;
  config.ctrl_port = 32769;
  httpd_uri_t streamUri = {
      .uri = "/stream",
      .method = HTTP_GET,
      .handler = streamHandler,
      .user_ctx = nullptr
  };
  if (httpd_start(&streamHttpd, &config) == ESP_OK) {
    httpd_register_uri_handler(streamHttpd, &streamUri);
  }
}

static void formatStatusJson(char* buf, size_t bufSize) {
  bool staOk = (WiFi.status() == WL_CONNECTED);
  snprintf(
      buf, bufSize,
      "{\"camera_initialized\":%s,\"camera_init_code\":%u,"
      "\"snapshot_path\":\"/foto\",\"stream_port\":81,\"stream_path\":\"/stream\","
      "\"ap_ip\":\"%s\",\"sta_connected\":%s,\"sta_ip\":\"%s\",\"rssi\":%d,\"uptime_ms\":%lu}",
      cameraStatus == ESP_OK ? "true" : "false",
      unsigned(cameraStatus),
      WiFi.softAPIP().toString().c_str(),
      staOk ? "true" : "false",
      staOk ? WiFi.localIP().toString().c_str() : "",
      staOk ? WiFi.RSSI() : 0,
      (unsigned long)millis());
}

static void printStatusJson(Print& out) {
  char json[320];
  formatStatusJson(json, sizeof(json));
  out.println(json);
}

static void pollSerial() {
  while (Serial.available() > 0) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') {
      if (serialLen > 0) {
        serialBuf[serialLen] = '\0';
        String cmd(serialBuf);
        cmd.trim();
        serialLen = 0;
        if (cmd == "STATUS") {
          printStatusJson(Serial);
        } else if (cmd.startsWith("SET_WIFI:")) {
          String rest = cmd.substring(9);
          int comma = rest.indexOf(',');
          if (comma > 0) {
            String ssid = rest.substring(0, comma);
            String pass = rest.substring(comma + 1);
            ssid.trim();
            prefs.begin("camwifi", false);
            prefs.putString("ssid", ssid);
            prefs.putString("pass", pass);
            prefs.end();
            WiFi.begin(ssid.c_str(), pass.c_str());
            Serial.println("{\"cmd\":\"SET_WIFI\",\"status\":\"connecting\"}");
          }
        } else if (cmd == "CLEAR_WIFI") {
          prefs.begin("camwifi", false);
          prefs.remove("ssid");
          prefs.remove("pass");
          prefs.end();
          WiFi.disconnect(false, true);
          Serial.println("{\"cmd\":\"CLEAR_WIFI\",\"status\":\"ok\"}");
        }
      }
    } else if (serialLen < sizeof(serialBuf) - 1) {
      serialBuf[serialLen++] = ch;
    }
  }
}

void setup() {
  pinMode(FLASH_LED_PIN, OUTPUT);
  digitalWrite(FLASH_LED_PIN, LOW);
  Serial.begin(115200);
  camMutex = xSemaphoreCreateMutex();
  esp_timer_create_args_t timerArgs{};
  timerArgs.callback = lampOff;
  if (esp_timer_create(&timerArgs, &lampTimer) != ESP_OK) lampTimer = nullptr;

  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.setAutoReconnect(true);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  WiFi.softAP(AP_SSID, AP_PASS, 1, false, 4);

  prefs.begin("camwifi", true);
  String savedSsid = prefs.getString("ssid", DEFAULT_STA_SSID);
  String savedPass = prefs.getString("pass", DEFAULT_STA_PASS);
  prefs.end();
  if (savedSsid.length() == 0) {
    savedSsid = DEFAULT_STA_SSID;
    savedPass = DEFAULT_STA_PASS;
  }
  if (savedSsid == "Poultry-Smartbox") {
    // Pastikan IP statis ESP32-CAM selalu 192.168.8.2 saat terhubung ke AP Poultry-Smartbox (192.168.8.1)
    WiFi.config(IPAddress(192, 168, 8, 2), IPAddress(192, 168, 8, 1), IPAddress(255, 255, 255, 0));
  }
  if (savedSsid.length()) {
    WiFi.begin(savedSsid.c_str(), savedPass.c_str());
  }

  web.on("/", HTTP_GET, []() {
    String hostIp = (WiFi.status() == WL_CONNECTED && web.client().localIP() != WiFi.softAPIP())
                        ? WiFi.localIP().toString()
                        : WiFi.softAPIP().toString();
    String page = "<!doctype html><meta charset='utf-8'><meta name='viewport' content='width=device-width'>"
                  "<h1>SMARTBOX - Kamera OV2640</h1>"
                  "<p><a href='/foto'>Ambil satu foto (/foto)</a> | "
                  "<a href='http://" + hostIp + ":81/stream' target='_blank'>Live Stream (:81/stream)</a> | "
                  "<a href='/status'>Status JSON</a></p>";
    if (WiFi.status() == WL_CONNECTED) {
      page += "<p>Alamat LAN (untuk Streamlit & Dashboard): <b>http://" + WiFi.localIP().toString() + "/foto</b></p>";
    }
    if (web.client().localIP() == WiFi.softAPIP()) {
      page += "<form method='post' action='/wifi'><p>Sambungkan ke Wi-Fi 2.4 GHz (atau AP Poultry-Smartbox)</p>"
              "<label>Nama Wi-Fi <input name='ssid' maxlength='32' required></label><br>"
              "<label>Sandi <input name='pass' type='password' maxlength='64'></label><br>"
              "<button>Sambungkan & Simpan</button></form>";
    }
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "text/html", page);
  });

  web.on("/wifi", HTTP_POST, []() {
    if (web.client().localIP() != WiFi.softAPIP()) {
      web.send(403, "text/plain", "Buka pengaturan melalui AP SMARTBOX-TEST.");
      return;
    }
    String ssid = web.arg("ssid");
    String pass = web.arg("pass");
    ssid.trim();
    if (!ssid.length() || ssid.length() > 32 || pass.length() > 64) {
      web.send(400, "text/plain", "Nama atau sandi Wi-Fi tidak valid.");
      return;
    }
    prefs.begin("camwifi", false);
    prefs.putString("ssid", ssid);
    prefs.putString("pass", pass);
    prefs.end();
    WiFi.begin(ssid.c_str(), pass.c_str());
    web.send(200, "text/html",
             "<!doctype html><meta charset='utf-8'><p>Sedang menyambungkan & menyimpan kredensial. "
             "Tunggu 10-15 detik, lalu <a href='/'>buka halaman utama</a>.</p>");
  });

  web.on("/foto", HTTP_GET, snapshot);

  web.on("/stream", HTTP_GET, []() {
    String host = web.hostHeader();
    int colon = host.indexOf(':');
    if (colon > 0) host = host.substring(0, colon);
    if (!host.length()) {
      host = (WiFi.status() == WL_CONNECTED && web.client().localIP() != WiFi.softAPIP())
          ? WiFi.localIP().toString()
          : WiFi.softAPIP().toString();
    }
    web.sendHeader("Location", "http://" + host + ":81/stream");
    web.send(302, "text/plain", "");
  });

  web.on("/lampu/nyala", HTTP_POST, []() {
    web.sendHeader("Access-Control-Allow-Origin", "*");
    if (!lampTimer) {
      web.send(503, "text/plain", "Kontrol lampu tidak tersedia");
      return;
    }
    esp_timer_stop(lampTimer);
    digitalWrite(FLASH_LED_PIN, HIGH);
    if (esp_timer_start_once(lampTimer, 3000000) != ESP_OK) {
      lampOff(nullptr);
      web.send(503, "text/plain", "Pengatur waktu lampu gagal");
      return;
    }
    web.sendHeader("Location", "/");
    web.send(303, "text/plain", "");
  });

  web.on("/lampu/mati", HTTP_POST, []() {
    web.sendHeader("Access-Control-Allow-Origin", "*");
    if (lampTimer) esp_timer_stop(lampTimer);
    lampOff(nullptr);
    web.sendHeader("Location", "/");
    web.send(303, "text/plain", "");
  });

  web.on("/status", HTTP_GET, []() {
    char json[320];
    formatStatusJson(json, sizeof(json));
    web.sendHeader("Access-Control-Allow-Origin", "*");
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "application/json", json);
  });

  cameraStatus = initCamera();
  web.begin();
  startStreamServer();
  printStatusJson(Serial);
}

void loop() {
  web.handleClient();
  pollSerial();
  static bool staPrinted = false;
  const bool connected = (WiFi.status() == WL_CONNECTED);
  if (connected && !staPrinted) {
    staPrinted = true;
    Serial.printf("{\"cam_sta\":\"connected\",\"ip\":\"%s\",\"foto\":\"http://%s/foto\"}\n",
                  WiFi.localIP().toString().c_str(),
                  WiFi.localIP().toString().c_str());
  } else if (!connected && staPrinted) {
    staPrinted = false;
    camRegisteredToEsp = false;
  }
  if (!camMdnsStarted && connected) {
    if (MDNS.begin("poultry-cam")) {
      MDNS.addService("http", "tcp", 80);
      camMdnsStarted = true;
    }
  }
  if (connected && !camRegisteredToEsp && (millis() - lastCamRegTryMs >= 8000)) {
    lastCamRegTryMs = millis();
    IPAddress espIp = MDNS.queryHost("poultry-esp", 600);
    if (espIp == IPAddress(0, 0, 0, 0) && WiFi.gatewayIP() == IPAddress(192, 168, 8, 1)) {
      espIp = IPAddress(192, 168, 8, 1);
    }
    if (espIp != IPAddress(0, 0, 0, 0)) {
      HTTPClient http;
      String regUrl = "http://" + espIp.toString() + "/cam_register?ip=" + WiFi.localIP().toString();
      if (http.begin(regUrl)) {
        http.setTimeout(1500);
        int code = http.GET();
        if (code == 200) {
          camRegisteredToEsp = true;
          Serial.printf("{\"cam_registered_to\":\"%s\"}\n", espIp.toString().c_str());
        }
        http.end();
      }
    }
  }
  delay(5);
}
