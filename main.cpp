#include <WiFi.h>
#include <PubSubClient.h>
#include <HTTPClient.h>

/* Pins */
constexpr int PIN_AO  = 32;   // Sensor input
constexpr int PIN_BUZ = 25;   // Buzzer
#ifndef LED_BUILTIN
  #define LED_BUILTIN 2
#endif
constexpr int PIN_LED = LED_BUILTIN;  // Status LED

/* ADC */
constexpr int   ADC_BITS = 12;
constexpr float ADC_FS   = 3.60f;
constexpr int   SAMPLES  = 16;
constexpr int   READ_US  = 120;

/* Buzzer */
constexpr bool     BUZ_ACTIVE_LOW = false;
constexpr uint32_t PULSE_ON_MS    = 150;

/* Levels */
constexpr float DV_L1  = 0.75f;
constexpr float DV_L2  = 1.50f;
constexpr float DV_L3  = 1.90f;
constexpr float DV_HYS = 0.12f;

constexpr uint32_t PERIOD_L0_MS = 3000;
constexpr uint32_t PERIOD_L1_MS = 2000;
constexpr uint32_t PERIOD_L2_MS = 1000;

/* Calibration */
constexpr uint32_t CALIB_MS       = 1500;
constexpr float    EMA_ALPHA_FAST = 0.20f;
float baselineV = 0.0f;
bool  calibrated = false;
unsigned long tStart = 0;

/* State */
enum Level : uint8_t { L0=0, L1=1, L2=2, L3=3 };
Level currentLevel = L0;

uint32_t      currentPeriodMs = PERIOD_L0_MS;
unsigned long lastPulseStart  = 0;
bool          buzOn           = false;
bool          deviceEnabled   = true;

bool ledOverride      = false;
bool ledOverrideState = false;

/* ThingsBoard Cloud */
const char* WIFI_SSID = "Fayrouzzz";
const char* WIFI_PASS = "Ff.778899";

const char*   TB_HOST  = "eu.thingsboard.cloud";
const uint16_t TB_PORT = 1883;
const char*   TB_TOKEN = "J7j8DA0P218PQwn4TMlW";

const char* TOPIC_TELE   = "v1/devices/me/telemetry";
const char* TOPIC_ATTR   = "v1/devices/me/attributes";
const char* TOPIC_RPC_IN = "v1/devices/me/rpc/request/+";

const char* TB_HTTP_BASE = "https://eu.thingsboard.cloud/api/v1/";

WiFiClient    espClient;
PubSubClient  mqtt(espClient);

/* Telemetry timing */
unsigned long tLastPub = 0;
const uint32_t PUB_MS  = 1000;
uint32_t      seq      = 0;

/* HTTP fallback */
unsigned long tLastHttp     = 0;
const uint32_t HTTP_PING_MS = 5000;

/* Helpers */
inline void buzzerWrite(bool on) {
  digitalWrite(PIN_BUZ, (on ^ BUZ_ACTIVE_LOW) ? HIGH : LOW);
  buzOn = on;
}
inline void ledWrite(bool on) {
  digitalWrite(PIN_LED, on ? HIGH : LOW);
}

float readAOvolts() {
  long acc = 0;
  for (int i = 0; i < SAMPLES; i++) {
    acc += analogRead(PIN_AO);
    delayMicroseconds(READ_US);
  }
  float avg = acc / float(SAMPLES);
  return (avg / ((1 << ADC_BITS) - 1)) * ADC_FS;
}

Level nextLevel(Level lvl, float absDv) {
  switch (lvl) {
    case L0:
      if (absDv >= DV_L3) return L3;
      if (absDv >= DV_L2) return L2;
      if (absDv >= DV_L1 + DV_HYS) return L1;
      return L0;
    case L1:
      if (absDv >= DV_L3) return L3;
      if (absDv >= DV_L2 + DV_HYS) return L2;
      if (absDv <= DV_L1 - DV_HYS) return L0;
      return L1;
    case L2:
      if (absDv >= DV_L3 + DV_HYS) return L3;
      if (absDv <= DV_L2 - DV_HYS) return L1;
      return L2;
    case L3:
      if (absDv <= DV_L3 - DV_HYS) return L2;
      return L3;
  }
  return lvl;
}

void applyLevel(Level lvl) {
  switch (lvl) {
    case L0: currentPeriodMs = PERIOD_L0_MS; break;
    case L1: currentPeriodMs = PERIOD_L1_MS; break;
    case L2: currentPeriodMs = PERIOD_L2_MS; break;
    case L3: currentPeriodMs = 0;            break;
  }
  if (currentPeriodMs && currentPeriodMs < PULSE_ON_MS)
    currentPeriodMs = PULSE_ON_MS;
}

void tickPulse() {
  unsigned long now = millis();
  if (currentPeriodMs == 0) {
    if (!buzOn) buzzerWrite(true);
    if (!ledOverride) ledWrite(true);
    return;
  }
  if (!buzOn && (now - lastPulseStart >= currentPeriodMs)) {
    buzzerWrite(true);
    if (!ledOverride) ledWrite(true);
    lastPulseStart = now;
  }
  if (buzOn && (now - lastPulseStart >= PULSE_ON_MS)) {
    buzzerWrite(false);
    if (!ledOverride) ledWrite(false);
  }
}

/* Connectivity */
void wifiEnsure() {
  if (WiFi.status() == WL_CONNECTED) return;
  static unsigned long lastWifiTry = 0;
  unsigned long now = millis();
  if (now - lastWifiTry < 3000) return;
  lastWifiTry = now;
  Serial.print(F("WiFi (re)connecting... "));
  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

void mqttEnsure() {
  if (mqtt.connected()) return;
  static unsigned long lastMqttTry = 0;
  unsigned long now = millis();
  if (now - lastMqttTry < 2000) return;
  lastMqttTry = now;
  if (WiFi.status() != WL_CONNECTED) return;
  String cid = String("esp32-flame-") + String((uint32_t)ESP.getEfuseMac(), HEX);
  Serial.print(F("MQTT -> TB ... "));
  bool ok = mqtt.connect(
    cid.c_str(),
    TB_TOKEN, "",
    TOPIC_ATTR, 0, true,
    "{\"status\":\"offline\"}"
  );
  if (ok) {
    Serial.println(F("OK"));
    mqtt.subscribe(TOPIC_RPC_IN);
    mqtt.publish(TOPIC_ATTR, "{\"status\":\"online\"}", true);
  } else {
    Serial.print(F("fail rc=")); Serial.println(mqtt.state());
  }
}

/* RPC */
void replyToRpc(const char* topic, const char* json) {
  const char* req = strstr(topic, "request/");
  if (!req) return;
  const char* idStr = req + 8;
  char respTopic[64] = {0};
  snprintf(respTopic, sizeof(respTopic), "v1/devices/me/rpc/response/%s", idStr);
  mqtt.publish(respTopic, json);
}

void onMqttMsg(char* topic, byte* payload, unsigned int len) {
  String msg; msg.reserve(len);
  for (unsigned int i = 0; i < len; i++) msg += (char)payload[i];
  Serial.printf("[TB RPC] %s -> %s\n", topic, msg.c_str());

  if (msg.indexOf("\"getOperation\"") >= 0) {
    replyToRpc(topic, deviceEnabled ? "{\"enabled\":true}" : "{\"enabled\":false}");
    return;
  }
  if (msg.indexOf("\"setOperation\"") >= 0 || msg.indexOf("\"setEnable\"") >= 0) {
    bool enable = (msg.indexOf("\"params\":true") >= 0);
    deviceEnabled = enable;
    mqtt.publish(TOPIC_ATTR, enable ? "{\"enabled\":true}" : "{\"enabled\":false}");
    replyToRpc(topic, enable ? "{\"enabled\":true}" : "{\"enabled\":false}");
    return;
  }
  if (msg.indexOf("\"setBuzzer\"") >= 0) {
    bool on = (msg.indexOf("\"params\":true") >= 0);
    buzzerWrite(on);
    if (!ledOverride) ledWrite(on);
    replyToRpc(topic, on ? "{\"buzzer\":\"ON\"}" : "{\"buzzer\":\"OFF\"}");
    return;
  }
  if (msg.indexOf("\"setLed\"") >= 0) {
    bool on = (msg.indexOf("\"params\":true") >= 0);
    ledOverride = true;
    ledOverrideState = on;
    ledWrite(on);
    replyToRpc(topic, on ? "{\"led\":\"ON\",\"override\":true}" : "{\"led\":\"OFF\",\"override\":true}");
    return;
  }
  if (msg.indexOf("\"getLed\"") >= 0) {
    bool ledIsOn = (digitalRead(PIN_LED) == HIGH);
    char resp[80];
    snprintf(resp, sizeof(resp),
             "{\"led\":\"%s\",\"override\":%s}",
             ledIsOn ? "ON" : "OFF",
             ledOverride ? "true" : "false");
    replyToRpc(topic, resp);
    return;
  }
  if (msg.indexOf("\"setLedFollow\"") >= 0) {
    bool follow = (msg.indexOf("\"params\":true") >= 0);
    ledOverride = !follow;
    if (follow) ledWrite(buzOn);
    else ledWrite(ledOverrideState);
    replyToRpc(topic, follow ? "{\"follow\":true}" : "{\"follow\":false}");
    return;
  }
}

/* Telemetry */
void publishTelemetry(float absDv, int lvl, float periodSec, bool buz) {
  if (!mqtt.connected()) return;
  static unsigned long lastPubMs = 0;
  unsigned long nowMs = millis();
  char json[192];
  snprintf(json, sizeof(json),
    "{\"seq\":%lu,\"V\":%.3f,\"level\":%d,\"period_s\":%.2f,\"buzzer\":\"%s\"}",
    (unsigned long)seq, absDv, lvl, periodSec, buz ? "ON":"OFF");
  mqtt.publish(TOPIC_TELE, json);
  lastPubMs = nowMs;
  seq++;
}

/* HTTP fallback */
void httpHeartbeat(uint32_t seqVal) {
  if (WiFi.status() != WL_CONNECTED) return;
  String url = String(TB_HTTP_BASE) + TB_TOKEN + "/telemetry";
  HTTPClient h;
  h.setTimeout(2000);
  h.begin(url);
  h.addHeader("Content-Type", "application/json");
  String body = String("{\"seq_http\":") + seqVal + "}";
  h.POST(body);
  h.end();
}

/* Arduino lifecycle */
void setup() {
  pinMode(PIN_BUZ, OUTPUT); buzzerWrite(false);
  pinMode(PIN_LED, OUTPUT); ledWrite(false);
  Serial.begin(115200);

  WiFi.setSleep(false);
  analogReadResolution(ADC_BITS);
  analogSetPinAttenuation(PIN_AO, ADC_11db);

  delay(300);
  baselineV = readAOvolts();
  tStart    = millis();
  calibrated = false;
  Serial.println(F("Calibrating baseline... keep sensor in NO-FLAME state."));

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  mqtt.setServer(TB_HOST, TB_PORT);
  mqtt.setCallback(onMqttMsg);
  mqtt.setKeepAlive(20);
  mqtt.setSocketTimeout(10);
  mqtt.setBufferSize(1024);
}

void loop() {
  wifiEnsure();
  mqttEnsure();
  mqtt.loop();

  if (!deviceEnabled) {
    buzzerWrite(false);
    if (!ledOverride) ledWrite(false);
    delay(50);
    return;
  }

  float v = readAOvolts();

  if (!calibrated){
    baselineV += EMA_ALPHA_FAST * (v - baselineV);
    bool notClipped = v < (ADC_FS - 0.05f);
    if (notClipped && millis() - tStart >= CALIB_MS){
      calibrated = true;
      Serial.print(F("Baseline set to ")); Serial.println(baselineV, 3);
    }
  }

  float absDv = fabsf(v - baselineV);
  Level newLevel = nextLevel(currentLevel, absDv);
  if (newLevel != currentLevel){
    currentLevel = newLevel;
    applyLevel(currentLevel);
  }

  tickPulse();

  if (millis() - tLastPub >= PUB_MS){
    float periodSec = currentPeriodMs / 1000.0f;
    publishTelemetry(absDv, (int)currentLevel, periodSec, buzOn);
    tLastPub = millis();
  }

  if ((int)currentLevel >= 1 && !mqtt.connected() && millis() - tLastHttp >= HTTP_PING_MS) {
    httpHeartbeat(seq);
    tLastHttp = millis();
  }

  static unsigned long t0 = 0;
  if (millis() - t0 > 500){
    float periodSec = currentPeriodMs / 1000.0f;
    Serial.print(F("DBG V=")); Serial.print(absDv, 3);
    Serial.print(F(" level=")); Serial.print((int)currentLevel);
    Serial.print(F(" period=")); Serial.print(periodSec, 2);
    Serial.print(F("s BUZ=")); Serial.print(buzOn ? "ON" : "OFF");
    Serial.print(F(" WiFi=")); Serial.print(WiFi.status()==WL_CONNECTED ? "OK" : "DROP");
    Serial.print(F(" MQTT=")); Serial.println(mqtt.connected() ? "OK" : "DROP");
    t0 = millis();
  }
}
