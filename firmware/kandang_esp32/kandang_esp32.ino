#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <DHT.h>
#include <ESP32Servo.h>
#include <ArduinoJson.h>
#include <Preferences.h>

// ================== KONFIGURASI ==================
const char* WIFI_SSID = "NAMA_WIFI";
const char* WIFI_PASS = "PASSWORD_WIFI";

// HiveMQ Cloud (TLS, port 8883)
const char* MQTT_HOST = "xxxxxxxxxxxx.s1.eu.hivemq.cloud";
const int   MQTT_PORT = 8883;
const char* MQTT_USER = "username_hivemq";
const char* MQTT_PASS = "password_hivemq";

// Harus sama dengan id_alat di tabel `alats` Laravel
const int   DEVICE_ID = 1;

// Pin
#define DHT_PIN     4
#define DHT_TYPE    DHT11
#define MQ_PIN      34
#define RELAY_FAN   26         // IN1
#define RELAY_LAMP  27         // IN2
#define SERVO_PIN   18

const bool RELAY_ACTIVE_LOW = true;   // ubah ke false jika relay aktif HIGH

// Servo MG90S
const int SERVO_CLOSED = 0;
const int SERVO_OPEN   = 90;          // sesuaikan dengan sudut buka atap

// MQ135
const float VCC_SENSOR    = 5.0;
const float DIVIDER_RATIO = 1.5;      // (R1+R2)/R2 pembagi tegangan
const float RL_KOHM       = 10.0;
const float R0_KOHM       = 10.0;     // KALIBRASI: Rs udara bersih / 3.6
const float MQ_PARA       = 102.2;
const float MQ_PARB       = -2.473;

const unsigned long SENSOR_INTERVAL = 5000;

// ================== VARIABEL ==================
struct Config {
  float nh3_max  = 20.0;
  float temp_min = 24.0;
  float temp_max = 32.0;
} cfg;

// Mode per aktuator. true = otomatis. Selalu mulai dari otomatis setelah boot (failsafe).
bool autoFan = true, autoLamp = true, autoRoof = true;

// Hysteresis
const float GAS_OFF_RATIO = 0.90;     // gas dianggap normal lagi di bawah 90% ambang
const float HYS_TEMP      = 1.0;      // DHT11 resolusi 1 derajat

// State hasil evaluasi sensor
bool gasState = false, hotState = false, coldState = false;

// Topik (dibentuk di setup dari DEVICE_ID): kandang/{id}/...
char T_SENSOR[40], T_STATUS[40], T_CONFIG[40], T_CMD[40], T_AVAIL[40];
char CLIENT_ID[32];

WiFiClientSecure net;
PubSubClient mqtt(net);
DHT dht(DHT_PIN, DHT_TYPE);
Servo roofServo;
Preferences prefs;

float temperature = NAN, humidity = NAN, nh3 = NAN;
bool fanOn = false, lampOn = false, roofOpen = false;
unsigned long lastSensor = 0, lastReconnect = 0;

// ================== AKTUATOR ==================
void writeRelay(int pin, bool on) {
  digitalWrite(pin, RELAY_ACTIVE_LOW ? !on : on);
}
void setFan(bool on)  { fanOn = on;  writeRelay(RELAY_FAN, on); }
void setLamp(bool on) { lampOn = on; writeRelay(RELAY_LAMP, on); }
void setRoof(bool open) {
  roofOpen = open;
  roofServo.write(open ? SERVO_OPEN : SERVO_CLOSED);
}

// ================== SENSOR ==================
float readNH3() {
  const int N = 20;
  float sum = 0;
  for (int i = 0; i < N; i++) {
    sum += analogReadMilliVolts(MQ_PIN);
    delay(5);
  }
  float vAdc = (sum / N) / 1000.0;
  float vOut = vAdc * DIVIDER_RATIO;
  if (vOut < 0.05 || vOut >= VCC_SENSOR) return NAN;

  float rs = ((VCC_SENSOR - vOut) / vOut) * RL_KOHM;
  Serial.printf("[MQ135] Vout=%.3fV Rs=%.2f kOhm\n", vOut, rs);

  return MQ_PARA * pow(rs / R0_KOHM, MQ_PARB);
}

// ================== LOGIKA OTOMATIS ==================
void evaluateSensors() {
  if (!isnan(nh3)) {
    if (nh3 > cfg.nh3_max) gasState = true;
    else if (nh3 < cfg.nh3_max * GAS_OFF_RATIO) gasState = false;
  }
  if (!isnan(temperature)) {
    if (temperature > cfg.temp_max) hotState = true;
    else if (temperature < cfg.temp_max - HYS_TEMP) hotState = false;

    if (temperature < cfg.temp_min) coldState = true;
    else if (temperature > cfg.temp_min + HYS_TEMP) coldState = false;
  }
}

void applyLogic() {
  evaluateSensors();
  bool gasOk = !isnan(nh3), tempOk = !isnan(temperature);

  // Sensor gagal baca -> aktuator dibiarkan di kondisi terakhir (failsafe)
  if (autoRoof && gasOk)            setRoof(gasState);
  if (autoFan  && (gasOk || tempOk)) setFan(gasState || hotState);
  if (autoLamp && tempOk)           setLamp(coldState);
}

// ================== MQTT ==================
void publishStatus() {
  JsonDocument doc;
  doc["fan"]  = fanOn ? 1 : 0;
  doc["lamp"] = lampOn ? 1 : 0;
  doc["roof"] = roofOpen ? 1 : 0;
  doc["auto"]["fan"]  = autoFan ? 1 : 0;
  doc["auto"]["lamp"] = autoLamp ? 1 : 0;
  doc["auto"]["roof"] = autoRoof ? 1 : 0;
  char buf[200];
  size_t n = serializeJson(doc, buf);
  mqtt.publish(T_STATUS, (const uint8_t*)buf, n, true);
}

void publishSensor() {
  JsonDocument doc;
  if (!isnan(temperature)) doc["temp"] = round(temperature * 10) / 10.0;
  if (!isnan(humidity))    doc["hum"]  = round(humidity * 10) / 10.0;
  if (!isnan(nh3))         doc["nh3"]  = round(nh3 * 10) / 10.0;
  char buf[160];
  size_t n = serializeJson(doc, buf);
  mqtt.publish(T_SENSOR, (const uint8_t*)buf, n);
}

void saveConfig() {
  prefs.begin("kandang", false);
  prefs.putFloat("nh3_max", cfg.nh3_max);
  prefs.putFloat("temp_min", cfg.temp_min);
  prefs.putFloat("temp_max", cfg.temp_max);
  prefs.end();
}

void loadConfig() {
  prefs.begin("kandang", true);
  cfg.nh3_max  = prefs.getFloat("nh3_max", cfg.nh3_max);
  cfg.temp_min = prefs.getFloat("temp_min", cfg.temp_min);
  cfg.temp_max = prefs.getFloat("temp_max", cfg.temp_max);
  prefs.end();
}

// nilai angka (0/1) = manual dengan state itu; "auto" = kembali otomatis
void applyCmd(JsonVariant v, bool &autoFlag, void (*setter)(bool)) {
  if (v.isNull()) return;
  if (v.is<const char*>()) {
    if (strcmp(v.as<const char*>(), "auto") == 0) autoFlag = true;
    return;
  }
  autoFlag = false;
  setter(v.as<int>() == 1);
}

void onMessage(char* topic, byte* payload, unsigned int len) {
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) {
    Serial.println("JSON tidak valid");
    return;
  }

  if (strcmp(topic, T_CONFIG) == 0) {
    float nmax = doc["nh3_max"] | cfg.nh3_max;
    float tmin = doc["temp_min"] | cfg.temp_min;
    float tmax = doc["temp_max"] | cfg.temp_max;
    if (tmax < tmin + 2) {            // tolak konfigurasi tidak masuk akal
      Serial.println("Config ditolak: temp_max harus >= temp_min + 2");
      return;
    }
    cfg.nh3_max = nmax; cfg.temp_min = tmin; cfg.temp_max = tmax;
    saveConfig();
    Serial.printf("Config: nh3_max=%.1f temp=%.1f-%.1f\n", cfg.nh3_max, cfg.temp_min, cfg.temp_max);
    applyLogic();
    publishStatus();
  }
  else if (strcmp(topic, T_CMD) == 0) {
    applyCmd(doc["fan"],  autoFan,  setFan);
    applyCmd(doc["lamp"], autoLamp, setLamp);
    applyCmd(doc["roof"], autoRoof, setRoof);
    applyLogic();                     // aktuator yang kembali ke auto langsung menyesuaikan
    publishStatus();
  }
}

bool connectMqtt() {
  Serial.print("Konek MQTT...");
  bool ok = mqtt.connect(CLIENT_ID, MQTT_USER, MQTT_PASS, T_AVAIL, 1, true, "offline");
  if (ok) {
    Serial.println("OK");
    mqtt.publish(T_AVAIL, "online", true);
    mqtt.subscribe(T_CONFIG, 1);
    mqtt.subscribe(T_CMD, 1);
    publishStatus();
  } else {
    Serial.printf("gagal rc=%d\n", mqtt.state());
  }
  return ok;
}

void connectWifi() {
  if (WiFi.status() == WL_CONNECTED) return;
  Serial.print("Konek WiFi");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 15000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println(WiFi.status() == WL_CONNECTED ? " OK" : " gagal");
}

// ================== SETUP & LOOP ==================
void setup() {
  Serial.begin(115200);

  snprintf(T_SENSOR, sizeof(T_SENSOR), "kandang/%d/sensor", DEVICE_ID);
  snprintf(T_STATUS, sizeof(T_STATUS), "kandang/%d/status", DEVICE_ID);
  snprintf(T_CONFIG, sizeof(T_CONFIG), "kandang/%d/config", DEVICE_ID);
  snprintf(T_CMD,    sizeof(T_CMD),    "kandang/%d/cmd", DEVICE_ID);
  snprintf(T_AVAIL,  sizeof(T_AVAIL),  "kandang/%d/availability", DEVICE_ID);
  snprintf(CLIENT_ID, sizeof(CLIENT_ID), "esp32-kandang-%d", DEVICE_ID);

  // Relay OFF sebelum pinMode agar tidak klik saat boot
  digitalWrite(RELAY_FAN, RELAY_ACTIVE_LOW ? HIGH : LOW);
  digitalWrite(RELAY_LAMP, RELAY_ACTIVE_LOW ? HIGH : LOW);
  pinMode(RELAY_FAN, OUTPUT);
  pinMode(RELAY_LAMP, OUTPUT);
  setFan(false);
  setLamp(false);

  roofServo.setPeriodHertz(50);
  roofServo.attach(SERVO_PIN, 500, 2400);
  setRoof(false);

  analogReadResolution(12);
  analogSetPinAttenuation(MQ_PIN, ADC_11db);
  dht.begin();

  loadConfig();

  net.setInsecure();   // produksi: net.setCACert(root CA HiveMQ / ISRG Root X1)
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMessage);
  mqtt.setBufferSize(512);

  connectWifi();
}

void loop() {
  // Non-blocking: logika kontrol tetap jalan walau WiFi/broker putus
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastReconnect > 10000) {
      lastReconnect = millis();
      connectWifi();
    }
  } else if (!mqtt.connected()) {
    if (millis() - lastReconnect > 5000) {
      lastReconnect = millis();
      connectMqtt();
    }
  } else {
    mqtt.loop();
  }

  if (millis() - lastSensor >= SENSOR_INTERVAL) {
    lastSensor = millis();

    temperature = dht.readTemperature();
    humidity    = dht.readHumidity();
    nh3         = readNH3();

    Serial.printf("T=%.1f H=%.1f NH3=%.1f ppm | fan=%d lamp=%d roof=%d | auto=%d%d%d\n",
                  temperature, humidity, nh3, fanOn, lampOn, roofOpen, autoFan, autoLamp, autoRoof);

    applyLogic();

    if (mqtt.connected()) {
      publishSensor();
      publishStatus();
    }
  }
}
