/*
 * Kontrol kandang ayam - ESP32 + MQTT
 * Sensor : DHT11 (GPIO4), MQ135 (GPIO34 via pembagi tegangan)
 * Aktuator: Relay IN1 GPIO26 = kipas, IN2 GPIO27 = lampu, Servo MG90S GPIO18 = atap
 *
 * Library (Library Manager): PubSubClient, DHT sensor library (Adafruit) + Adafruit Unified Sensor,
 *                            ESP32Servo, ArduinoJson (v7)
 */

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <DHT.h>
#include <ESP32Servo.h>
#include <ArduinoJson.h>
#include <Preferences.h>

// =====================================================================
//                         KONFIGURASI (ISI DI SINI)
// =====================================================================
const char* WIFI_SSID = "OPPO A6";
const char* WIFI_PASS = "987654321";

// ---- PILIH SALAH SATU BROKER ----

// Opsi A: broker publik (tanpa login, tanpa TLS) - hanya untuk uji coba
#define USE_TLS 0
const char* MQTT_HOST = "broker.hivemq.com";
const int   MQTT_PORT = 1883;
const char* MQTT_USER = "";     // kosongkan jika broker tanpa login
const char* MQTT_PASS = "";

// Opsi B: HiveMQ Cloud (aman). Hapus tanda komentar blok ini, komentari Opsi A
// #define USE_TLS 1
// const char* MQTT_HOST = "xxxxxxxxxxxx.s1.eu.hivemq.cloud";
// const int   MQTT_PORT = 8883;
// const char* MQTT_USER = "username_hivemq_esp32";
// const char* MQTT_PASS = "password_hivemq_esp32";

// Awalan topik. HARUS sama dengan MQTT_TOPIC_PREFIX di .env Laravel.
// Di broker publik, pakai awalan unik agar tidak bentrok/diakses orang lain.
const char* TOPIC_PREFIX = "primafarm-x7k2q9/kandang";

// Harus sama dengan id_alat di tabel `alats` Laravel
const int   DEVICE_ID = 1;

// Client ID harus unik di broker. Untuk broker publik, tambahkan akhiran acak sendiri.
const char* CLIENT_ID_BASE = "esp32-kandang-x7k2q9";

// =====================================================================
//                              PIN & KALIBRASI
// =====================================================================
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
const float VCC_SENSOR    = 5.0;      // supply modul MQ135
const float DIVIDER_RATIO = 1.5;      // (R1+R2)/R2 pembagi tegangan, mis. 10k+20k = 1.5
const float RL_KOHM       = 10.0;     // resistor beban di modul (cek di PCB)
const float R0_KOHM       = 10.0;     // KALIBRASI: Rs udara bersih / 3.6 (lihat Serial Monitor)
const float MQ_PARA       = 102.2;    // kurva pendekatan NH3
const float MQ_PARB       = -2.473;

const unsigned long SENSOR_INTERVAL = 5000;   // baca & kirim data (ms)

// =====================================================================
//                              VARIABEL
// =====================================================================
struct Config {
  float nh3_max  = 20.0;
  float temp_min = 24.0;
  float temp_max = 32.0;
} cfg;

// Mode per aktuator. true = otomatis. Selalu mulai otomatis setelah boot (failsafe).
bool autoFan = true, autoLamp = true, autoRoof = true;

// Hysteresis
const float GAS_OFF_RATIO = 0.90;     // gas dianggap normal lagi di bawah 90% ambang
const float HYS_TEMP      = 1.0;      // DHT11 resolusi 1 derajat

// State hasil evaluasi sensor
bool gasState = false, hotState = false, coldState = false;

char T_SENSOR[80], T_STATUS[80], T_CONFIG[80], T_CMD[80], T_AVAIL[80];
char CLIENT_ID[48];

#if USE_TLS
WiFiClientSecure net;
#else
WiFiClient net;
#endif
PubSubClient mqtt(net);
DHT dht(DHT_PIN, DHT_TYPE);
Servo roofServo;
Preferences prefs;

float temperature = NAN, humidity = NAN, nh3 = NAN;
bool fanOn = false, lampOn = false, roofOpen = false;
unsigned long lastSensor = 0, lastReconnect = 0;

// =====================================================================
//                              AKTUATOR
// =====================================================================
void writeRelay(int pin, bool on) {
  digitalWrite(pin, RELAY_ACTIVE_LOW ? !on : on);
}
void setFan(bool on)  { fanOn = on;  writeRelay(RELAY_FAN, on); }
void setLamp(bool on) { lampOn = on; writeRelay(RELAY_LAMP, on); }
void setRoof(bool open) {
  roofOpen = open;
  roofServo.write(open ? SERVO_OPEN : SERVO_CLOSED);
}

// =====================================================================
//                               SENSOR
// =====================================================================
float readNH3() {
  const int N = 20;
  float sum = 0;
  for (int i = 0; i < N; i++) {
    sum += analogReadMilliVolts(MQ_PIN);
    delay(5);
  }
  float vAdc = (sum / N) / 1000.0;           // volt di pin ESP32
  float vOut = vAdc * DIVIDER_RATIO;         // volt asli di pin AO
  if (vOut < 0.05 || vOut >= VCC_SENSOR) return NAN;

  float rs = ((VCC_SENSOR - vOut) / vOut) * RL_KOHM;
  Serial.printf("[MQ135] Vout=%.3fV Rs=%.2f kOhm\n", vOut, rs);   // untuk kalibrasi R0

  return MQ_PARA * pow(rs / R0_KOHM, MQ_PARB);
}

// =====================================================================
//                           LOGIKA OTOMATIS
// =====================================================================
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
  if (autoRoof && gasOk)             setRoof(gasState);                // atap: hanya karena gas
  if (autoFan  && (gasOk || tempOk)) setFan(gasState || hotState);     // kipas: gas ATAU panas
  if (autoLamp && tempOk)            setLamp(coldState);               // lampu: dingin
}

// =====================================================================
//                                MQTT
// =====================================================================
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

// angka 0/1 = manual dengan state itu; "auto" = kembali otomatis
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
    float nmax = doc["nh3_max"]  | cfg.nh3_max;
    float tmin = doc["temp_min"] | cfg.temp_min;
    float tmax = doc["temp_max"] | cfg.temp_max;
    if (tmax < tmin + 2) {             // tolak konfigurasi yang tidak masuk akal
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
    applyLogic();                      // aktuator yang kembali ke auto langsung menyesuaikan
    publishStatus();
  }
}

bool connectMqtt() {
  Serial.print("Konek MQTT...");
  bool ok;
  if (strlen(MQTT_USER) > 0) {
    ok = mqtt.connect(CLIENT_ID, MQTT_USER, MQTT_PASS, T_AVAIL, 1, true, "offline");
  } else {
    ok = mqtt.connect(CLIENT_ID, T_AVAIL, 1, true, "offline");    // tanpa login
  }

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

bool wifiWasUp = false;

// Non-blocking: hanya memulai percobaan koneksi, hasilnya dicek di loop().
void connectWifi() {
  Serial.printf("Mulai konek WiFi ke \"%s\"...\n", WIFI_SSID);
  WiFi.disconnect(true);      // batalkan percobaan sebelumnya (mencegah "cannot set config")
  delay(100);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

// =====================================================================
//                            SETUP & LOOP
// =====================================================================
void setup() {
  Serial.begin(115200);

  snprintf(T_SENSOR, sizeof(T_SENSOR), "%s/%d/sensor",       TOPIC_PREFIX, DEVICE_ID);
  snprintf(T_STATUS, sizeof(T_STATUS), "%s/%d/status",       TOPIC_PREFIX, DEVICE_ID);
  snprintf(T_CONFIG, sizeof(T_CONFIG), "%s/%d/config",       TOPIC_PREFIX, DEVICE_ID);
  snprintf(T_CMD,    sizeof(T_CMD),    "%s/%d/cmd",          TOPIC_PREFIX, DEVICE_ID);
  snprintf(T_AVAIL,  sizeof(T_AVAIL),  "%s/%d/availability", TOPIC_PREFIX, DEVICE_ID);
  snprintf(CLIENT_ID, sizeof(CLIENT_ID), "%s-%d", CLIENT_ID_BASE, DEVICE_ID);

  // Relay OFF sebelum pinMode agar tidak klik saat boot
  digitalWrite(RELAY_FAN,  RELAY_ACTIVE_LOW ? HIGH : LOW);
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

#if USE_TLS
  net.setInsecure();   // produksi: ganti dengan net.setCACert(root CA HiveMQ / ISRG Root X1)
#endif
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMessage);
  mqtt.setBufferSize(512);

  connectWifi();
  lastReconnect = millis();
}

void loop() {
  // Non-blocking: logika kontrol tetap jalan walau WiFi/broker putus
  if (WiFi.status() != WL_CONNECTED) {
    wifiWasUp = false;
    if (millis() - lastReconnect > 20000) {
      lastReconnect = millis();
      // 1 = SSID tidak ditemukan, 4 = gagal konek (password salah), 6 = terputus
      Serial.printf("WiFi belum tersambung, status=%d\n", WiFi.status());
      connectWifi();
    }
  } else {
    if (!wifiWasUp) {
      wifiWasUp = true;
      Serial.print("WiFi OK, IP: ");
      Serial.println(WiFi.localIP());
    }
    if (!mqtt.connected()) {
      if (millis() - lastReconnect > 5000) {
        lastReconnect = millis();
        connectMqtt();
      }
    } else {
      mqtt.loop();
    }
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
