// ESP32-S3: I2C slave, Wi-Fi station, MQTT. Xem README.md
#include <Arduino.h>
#if !defined(ARDUINO_ARCH_ESP32) || !defined(CONFIG_IDF_TARGET_ESP32S3)
#error "Chon Board ESP32S3 Dev Module."
#endif

#include <Wire.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include "secrets.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

// Moi giao dich truyen 32 byte JSON, them khoang trang o cuoi neu can.
class I2CProtocol {
public:
  enum { ESP_ADDRESS = 0x08, FRAME_SIZE = 32 };
  struct Command { uint8_t sequence, led; };
  struct Status {
    bool sensorOK, sampled;
    uint16_t temperature10, humidity10;
    uint8_t led, sequence, sampleCounter;
  };

private:
  // Doc dung khuon JSON cua bai, voi con tro gioi han boi cuoi goi.
  struct JsonReader {
    const char *position;
    const char *end;

    bool consume(const char *expected) {
      while (*expected) {
        if (position == end || *position != *expected) return false;
        ++position;
        ++expected;
      }
      return true;
    }

    bool number(uint16_t &value, uint16_t maximum) {
      const char *start = position;
      value = 0;
      while (position != end && *position >= '0' && *position <= '9') {
        uint32_t next = (uint32_t)value * 10 + (*position - '0');
        if (next > maximum) return false;
        value = (uint16_t)next;
        ++position;
      }
      return position != start && (*start != '0' || position - start == 1);
    }
  };

  // CRC-8 tren cac ky tu JSON truoc gia tri CRC, da thuc 0x07, init 0.
  static uint8_t crc8(const uint8_t *p, size_t n) {
    uint8_t crc = 0;
    for (size_t i = 0; i < n; ++i) {
      crc ^= p[i];
      for (uint8_t b = 0; b < 8; ++b)
        crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
    }
    return crc;
  }

  static bool finishFrame(char *json, int prefixLength, const char *closing, uint8_t *out) {
    if (prefixLength < 0 || prefixLength >= FRAME_SIZE) return false;
    uint8_t crc = crc8((const uint8_t *)json, (size_t)prefixLength);
    int suffixLength = snprintf(json + prefixLength, FRAME_SIZE + 1 - prefixLength,
                                "%u%s", (unsigned)crc, closing);
    if (suffixLength < 0 || prefixLength + suffixLength > FRAME_SIZE) return false;
    size_t length = (size_t)(prefixLength + suffixLength);
    memcpy(out, json, length);
    memset(out + length, ' ', FRAME_SIZE - length);
    return true;
  }

  static bool readChecksum(JsonReader &reader, const uint8_t *frame, const char *closing) {
    size_t length = (size_t)(reader.position - (const char *)frame);
    uint16_t expected;
    if (!reader.number(expected, 255) || !reader.consume(closing)) return false;
    while (reader.position != reader.end && *reader.position == ' ') ++reader.position;
    return reader.position == reader.end && crc8(frame, length) == expected;
  }

public:
  static bool encodeCommand(const Command &c, uint8_t *out) {
    char json[FRAME_SIZE + 1];
    int length = snprintf(json, sizeof(json), "{\"led\":%u,\"seq\":%u,\"crc\":",
                          (unsigned)c.led, (unsigned)c.sequence);
    return finishFrame(json, length, "}", out);
  }

  static bool decodeStatus(const uint8_t *p, size_t n, Status &out) {
    if (n != FRAME_SIZE) return false;
    JsonReader reader = {(const char *)p, (const char *)p + n};
    Status s = {};
    uint16_t flags, led, sequence, sampleCounter;
    if (!reader.consume("{\"d\":[") || !reader.number(s.temperature10, 500) ||
        !reader.consume(",") || !reader.number(s.humidity10, 1000) ||
        !reader.consume(",") || !reader.number(flags, 3) || flags == 1 ||
        !reader.consume(",") || !reader.number(led, 1) ||
        !reader.consume(",") || !reader.number(sequence, 255) ||
        !reader.consume(",") || !reader.number(sampleCounter, 255) ||
        !reader.consume(",") || !readChecksum(reader, p, "]}")) return false;
    s.sensorOK = (flags & 1) != 0;
    s.sampled = (flags & 2) != 0;
    s.led = (uint8_t)led;
    s.sequence = (uint8_t)sequence;
    s.sampleCounter = (uint8_t)sampleCounter;
    out = s;
    return true;
  }
};

class ButtonDebouncer {
  bool raw, stable;
  uint32_t changedAt;
public:
  ButtonDebouncer() : raw(false), stable(false), changedAt(0) {}
  void begin(bool pressed, uint32_t now) { raw = stable = pressed; changedAt = now; }
  bool update(bool pressed, uint32_t now) {
    if (pressed != raw) { raw = pressed; changedAt = now; }
    if (raw != stable && (uint32_t)(now - changedAt) >= 35) {
      stable = raw;
      return stable; // Chi mot su kien khi NHAN; giu nut khong dao den lien tuc.
    }
    return false;
  }
};

class Application {
  enum { SDA_PIN = 4, SCL_PIN = 5, BUTTON_PIN = 6 };
  WiFiClient tcp;
  PubSubClient mqtt{tcp};
  uint32_t lastAttempt = 0;
  int reportedLed = -2;
  ButtonDebouncer button;
  I2CProtocol::Status status;
  I2CProtocol::Command command;
  portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
  uint8_t receiveData[I2CProtocol::FRAME_SIZE], transmitData[I2CProtocol::FRAME_SIZE];
  bool receiveWaiting, initialized, earlyPressParity, pending, haveSample;
  uint8_t sampleCounter;
  uint32_t lastGood, lastReport;
  static Application *active;

  static void receiveEvent(int count) {
    if (!active) return;
    uint8_t bytes[I2CProtocol::FRAME_SIZE]; size_t n = 0;
    while (Wire.available()) {
      uint8_t b = (uint8_t)Wire.read();
      if (n < sizeof(bytes)) bytes[n] = b;
      ++n;
    }
    if (count != I2CProtocol::FRAME_SIZE || n != sizeof(bytes)) return;
    portENTER_CRITICAL(&active->guard);
    memcpy(active->receiveData, bytes, sizeof(bytes)); active->receiveWaiting = true;
    portEXIT_CRITICAL(&active->guard);
  }
  static void requestEvent() {
    if (!active) return;
    uint8_t bytes[I2CProtocol::FRAME_SIZE];
    portENTER_CRITICAL(&active->guard);
    memcpy(bytes, active->transmitData, sizeof(bytes));
    portEXIT_CRITICAL(&active->guard);
    Wire.write(bytes, sizeof(bytes)); // Tra cache, khong doc nut/Serial o callback.
  }
  void publishCommand() {
    uint8_t bytes[I2CProtocol::FRAME_SIZE];
    if (!initialized || !I2CProtocol::encodeCommand(command, bytes)) {
      // Gia tri JSON null bao chua co lenh, UNO se bo qua.
      memset(bytes, ' ', sizeof(bytes));
      memcpy(bytes, "null", 4);
    }
    portENTER_CRITICAL(&guard); memcpy(transmitData, bytes, sizeof(bytes)); portEXIT_CRITICAL(&guard);
  }
  void receiveStatus(uint32_t now) {
    uint8_t bytes[I2CProtocol::FRAME_SIZE]; bool ready;
    portENTER_CRITICAL(&guard);
    ready = receiveWaiting;
    if (ready) { memcpy(bytes, receiveData, sizeof(bytes)); receiveWaiting = false; }
    portEXIT_CRITICAL(&guard);
    I2CProtocol::Status incoming;
    if (!ready || !I2CProtocol::decodeStatus(bytes, sizeof(bytes), incoming)) return;
    status = incoming; lastGood = now;
    if (!initialized) {
      command.sequence = incoming.sequence;
      command.led = incoming.led ^ (earlyPressParity ? 1 : 0);
      if (earlyPressParity) ++command.sequence;
      earlyPressParity = false; initialized = true; publishCommand();
    }
    pending = status.sequence != command.sequence || status.led != command.led;
    if (incoming.sampled && (!haveSample || sampleCounter != incoming.sampleCounter)) {
      haveSample = true; sampleCounter = incoming.sampleCounter;
      Serial.print("UNO_JSON=");
      Serial.write(bytes, sizeof(bytes));
      Serial.println();
      Serial.print("UNO T10="); Serial.print(incoming.temperature10);
      Serial.print(" H10="); Serial.print(incoming.humidity10);
      Serial.print(" DHT="); Serial.println(incoming.sensorOK ? "OK" : "ERR");
    }
    if (!incoming.sampled) haveSample = false;
  }

  bool unoOnline(uint32_t now) const {
    return initialized && (uint32_t)(now - lastGood) <= 2000;
  }

  // Nut that va web cung cap nhat lenh cho lan doc I2C tiep theo cua Uno.
  void setLed(uint8_t target) {
    if (command.led == target) return;
    command.led = target;
    ++command.sequence;
    pending = true;
    publishCommand();
  }

  void pressed() {
    if (!initialized) { earlyPressParity = !earlyPressParity; return; }
    setLed(command.led ^ 1);
    Serial.print("NUT: MUON LED="); Serial.println(command.led);
  }

  void telemetry() {
    const bool online = unoOnline(millis());
    const char *dht = "offline";
    char temperature[8] = "null";
    char humidity[8] = "null";
    char led[5] = "null";
    if (online) {
      led[0] = status.led ? '1' : '0';
      led[1] = '\0';
      dht = "waiting";
      if (status.sampled) dht = status.sensorOK ? "ok" : "error";
      if (status.sampled && status.sensorOK) {
        snprintf(temperature, sizeof(temperature), "%u.%u",
                 (unsigned)(status.temperature10 / 10), (unsigned)(status.temperature10 % 10));
        snprintf(humidity, sizeof(humidity), "%u.%u",
                 (unsigned)(status.humidity10 / 10), (unsigned)(status.humidity10 % 10));
      }
    }
    char json[160];
    snprintf(json, sizeof(json),
             "{\"i2c\":%s,\"dht\":\"%s\",\"temperature\":%s,\"humidity\":%s,"
             "\"led\":%s,\"pending\":%s}",
             online ? "true" : "false", dht, temperature, humidity, led,
             online && pending ? "true" : "false");
    mqtt.publish(MQTT_BASE "/telemetry", json);
  }
  void serviceNetwork(uint32_t now) {
    if (WiFi.status() != WL_CONNECTED) return;
    if (!mqtt.connected()) {
      if (now - lastAttempt < 5000) return;
      lastAttempt = now;
      char id[32];
      snprintf(id, sizeof(id), "huce-%llx", (unsigned long long)ESP.getEfuseMac());
      if (!mqtt.connect(id, MQTT_BASE "/presence", 1, true, "offline")) return;
      mqtt.subscribe(MQTT_BASE "/cmd", 1);
      mqtt.publish(MQTT_BASE "/presence", "online", true);
      reportedLed = -2;
      lastReport = now - 5000;
    }
    mqtt.loop();
    int actual = unoOnline(millis()) ? status.led : -1;
    if (actual != reportedLed && mqtt.publish(MQTT_BASE "/led", actual < 0 ? "null" : actual ? "1" : "0", true))
      reportedLed = actual;
    if (now - lastReport >= 5000) {
      telemetry();
      lastReport = now;
    }
  }

public:
  Application() : status{}, command{}, receiveData{}, transmitData{}, receiveWaiting(false),
    initialized(false), earlyPressParity(false), pending(false), haveSample(false),
    sampleCounter(0), lastGood(0), lastReport(0) {}
  void begin() {
    Serial.begin(115200);
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    button.begin(digitalRead(BUTTON_PIN) == LOW, millis());
    active = this; publishCommand();
    Wire.onReceive(receiveEvent); Wire.onRequest(requestEvent);
    bool ok = Wire.begin((uint8_t)I2CProtocol::ESP_ADDRESS, SDA_PIN, SCL_PIN, 20000);
    Serial.println(ok ? "ESP I2C SLAVE 0x08 IO4/IO5 JSON READY" : "LOI KHOI TAO I2C SLAVE");
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    mqtt.setServer("broker.hivemq.com", 1883);
    mqtt.setSocketTimeout(2);
    mqtt.setCallback([this](char*, uint8_t* data, unsigned int len) {
      if (len == 1 && (data[0] == '0' || data[0] == '1') && unoOnline(millis()))
        setLed(data[0] - '0');
    });
  }
  void run() {
    uint32_t now = millis();
    receiveStatus(now);
    if (button.update(digitalRead(BUTTON_PIN) == LOW, now)) pressed();
    serviceNetwork(now);
  }
};
Application *Application::active = nullptr;

Application app;
void setup() { app.begin(); }
void loop() { app.run(); }

