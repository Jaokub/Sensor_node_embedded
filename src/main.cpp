#include <WiFi.h>
#include <esp_now.h>
#include <DHT.h>
#include "esp_wifi.h"

// ===== DHT (KY-015) =====
#define DHT_PIN   18
#define DHTTYPE   DHT11
DHT dht(DHT_PIN, DHTTYPE);

// ===== I/O =====
#define TRACKING_PIN   5
#define FLAME_PIN      32
#define INFRARED_PIN   4   // เปลี่ยนตามขาที่คุณต่อจริง

// ===== MAC ของ Gateway =====
// แก้ให้ตรงกับที่ Serial ฝั่ง gateway พิมพ์ออกมา
uint8_t gatewayMac[] = {0x28, 0x56, 0x2F, 0x49, 0x5C, 0x48};

// ===== struct ที่จะส่ง (ต้องตรงกับฝั่ง gateway) =====
typedef struct __attribute__((packed)) {
  float temp;
  float hum;
  uint8_t tracking;
  uint8_t flame;
  uint8_t infrared;
} SensorPacket;

unsigned long lastSend = 0;
float lastTemp = NAN, lastHum = NAN;

const int SEND_INTERVAL_MS = 250;   // ส่งทุก 2 วิ
const int MAX_RETRY = 3;

// ---------- debug error code จาก esp_now_send ----------
void printEspNowError(esp_err_t result) {
  Serial.print("esp_now_send error code = ");
  Serial.println(result);
  if (result == ESP_ERR_ESPNOW_NOT_INIT)       Serial.println("ESPNOW not init");
  else if (result == ESP_ERR_ESPNOW_ARG)       Serial.println("Invalid argument");
  else if (result == ESP_ERR_ESPNOW_IF)        Serial.println("Invalid interface");
  else if (result == ESP_ERR_ESPNOW_NO_MEM)    Serial.println("No memory");
  else if (result == ESP_ERR_ESPNOW_NOT_FOUND) Serial.println("Peer not found");
  else if (result == ESP_ERR_ESPNOW_INTERNAL)  Serial.println("Internal error");
  else if (result == ESP_ERR_ESPNOW_EXIST)     Serial.println("Peer exists");
}

// ---------- ฟังก์ชันส่งแบบมี retry ----------
bool sendPacketWithRetry(SensorPacket *pkt) {
  for (int i = 0; i < MAX_RETRY; i++) {
    esp_err_t result = esp_now_send(gatewayMac, (uint8_t*)pkt, sizeof(SensorPacket));
    if (result == ESP_OK) {
      Serial.print("esp_now_send try ");
      Serial.print(i + 1);
      Serial.println(" -> OK (queued)");
      return true;
    } else {
      Serial.print("esp_now_send try ");
      Serial.print(i + 1);
      Serial.println(" -> FAIL (no queue)");
      printEspNowError(result);
      delay(50);  // เว้นนิดนึงก่อนลองใหม่
    }
  }
  return false;
}

// callback หลังส่งเสร็จ (ดูว่า gateway ACK มั้ย)
void onSent(const uint8_t *mac_addr, esp_now_send_status_t status) {
  Serial.print("ESP-NOW send status (ACK) : ");
  Serial.println(status == ESP_NOW_SEND_SUCCESS ? "Success" : "Fail");
}

void setup() {
  Serial.begin(115200);
  dht.begin();

  pinMode(TRACKING_PIN, INPUT);
  pinMode(FLAME_PIN, INPUT);
  pinMode(INFRARED_PIN, INPUT);

  // ใช้โหมด STA สำหรับ ESP-NOW
  WiFi.mode(WIFI_STA);

  // ปิด power save (ไม่ให้มันหลับ) + ดันกำลังส่งขึ้นสุด
  WiFi.setSleep(false);                     // สำคัญมาก เวลาใช้ ESP-NOW ร่วมกับ WiFi
  WiFi.setTxPower(WIFI_POWER_19_5dBm);      // กำลังส่งสูงสุด

  // บังคับ channel ให้ตรงกับ gateway (คุณได้เลข 6)
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  Serial.print("Sensor Node MAC: ");
  Serial.println(WiFi.macAddress());
  Serial.print("Sensor Node WiFi channel: ");
  Serial.println(WiFi.channel());

  // เริ่ม ESP-NOW
  if (esp_now_init() != ESP_OK) {
    Serial.println("Error initializing ESP-NOW");
    return;
  }

  esp_now_register_send_cb(onSent);

  // เพิ่ม peer (gateway)
  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, gatewayMac, 6);
  peerInfo.channel = 0;      // ใช้ channel ปัจจุบัน
  peerInfo.encrypt = false;

  if (esp_now_add_peer(&peerInfo) != ESP_OK) {
    Serial.println("Failed to add peer");
  } else {
    Serial.println("Peer added OK");
  }
}

void loop() {
  unsigned long now = millis();
  if (now - lastSend < SEND_INTERVAL_MS) return;
  lastSend = now;

  float h = dht.readHumidity();
  float t = dht.readTemperature();

  if (isnan(h) || isnan(t)) {
    Serial.println("Failed to read from DHT, use last value if exist");
    if (isnan(lastTemp) || isnan(lastHum)) {
      // ยังไม่มีค่าเก่าเลย ไม่ต้องส่ง
      return;
    }
    t = lastTemp;
    h = lastHum;
  } else {
    lastTemp = t;
    lastHum  = h;
  }

  uint8_t tracking  = digitalRead(TRACKING_PIN);
  uint8_t flameRaw  = digitalRead(FLAME_PIN);
  uint8_t infrared  = digitalRead(INFRARED_PIN);

  // ถ้า flame เป็น active-low (LOW = ไฟไหม้) ให้ใช้แบบนี้:
  // uint8_t flame = (flameRaw == LOW) ? 1 : 0;
  uint8_t flame = flameRaw;  // ตอนนี้ส่งค่าดิบไปก่อน

  SensorPacket pkt;
  pkt.temp      = t;
  pkt.hum       = h;
  pkt.tracking  = tracking;
  pkt.flame     = flame;
  pkt.infrared  = infrared;

  Serial.println("===== SENDING ESP-NOW PACKET =====");
  Serial.print("Temp      : "); Serial.println(t);
  Serial.print("Hum       : "); Serial.println(h);
  Serial.print("Tracking  : "); Serial.println(tracking);
  Serial.print("Flame     : "); Serial.println(flame);
  Serial.print("Infrared  : "); Serial.println(infrared);

  bool ok = sendPacketWithRetry(&pkt);
  if (!ok) {
    Serial.println("All retries failed for this packet");
  }
}