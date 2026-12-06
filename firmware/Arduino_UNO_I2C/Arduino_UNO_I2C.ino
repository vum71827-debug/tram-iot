/*
  ARDUINO UNO R3 - DHT11, LCD va HW-479
  Mo Arduino_UNO_I2C.ino, chon Board Arduino Uno va dung cong COM cua Uno.

  Uno doc DHT11, cap nhat LCD va dieu khien den. Uno la I2C master.
  D10 (SDA) va D11 (SCL) giao tiep voi ESP32-S3 dia chi 0x08.
  Moi duong SDA/SCL co mot dien tro 1 kOhm keo len ESP 3V3.
  D10/D11 chi keo LOW hoac nha INPUT. Hai bo dung chung GND.
  LCD dung bus rieng A4 (SDA), A5 (SCL), nguon 5V cua Uno.
  DHT11 DATA=D2. HW-479 R=D8 qua 1 kOhm, chan am noi GND.

  Thu vien: DHT sensor library, Adafruit Unified Sensor, hd44780 (Bill Perry).
  Serial Monitor 115200. Xem BAT_DAU.html de nap va noi mach.
*/
#include <Arduino.h>
#if !defined(ARDUINO_AVR_UNO)
#error "Chon Board Arduino Uno."
#endif

#include <Wire.h>
#include <DHT.h>
#include <hd44780.h>
#include <hd44780ioClass/hd44780_I2Cexp.h>
#include <math.h>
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
  static bool decodeCommand(const uint8_t *p, size_t n, Command &out) {
    if (n != FRAME_SIZE) return false;
    JsonReader reader = {(const char *)p, (const char *)p + n};
    uint16_t led, sequence;
    if (!reader.consume("{\"led\":") || !reader.number(led, 1) ||
        !reader.consume(",\"seq\":") || !reader.number(sequence, 255) ||
        !reader.consume(",\"crc\":") || !readChecksum(reader, p, "}")) return false;
    out.led = (uint8_t)led;
    out.sequence = (uint8_t)sequence;
    return true;
  }

  static bool encodeStatus(const Status &s, uint8_t *out) {
    char json[FRAME_SIZE + 1];
    unsigned flags = (s.sensorOK ? 1 : 0) | (s.sampled ? 2 : 0);
    int length = snprintf(json, sizeof(json), "{\"d\":[%u,%u,%u,%u,%u,%u,",
                          (unsigned)s.temperature10, (unsigned)s.humidity10, flags,
                          (unsigned)s.led, (unsigned)s.sequence, (unsigned)s.sampleCounter);
    return finishFrame(json, length, "]}", out);
  }
};

// I2C master bang GPIO: chi keo LOW hoac nha INPUT, KHONG phat HIGH 5V.
// Hai dien tro ROI keo SDA/SCL len ESP 3V3. Khong dung INPUT_PULLUP.
// Chi mot master. Nho hon 20 kHz; cho clock stretching toi da 50 ms.
class SoftI2CMaster {
  uint8_t sda, scl;
  static void pause() { delayMicroseconds(25); }
  static void release(uint8_t pin) {
    digitalWrite(pin, LOW); pinMode(pin, INPUT);
  }
  static void pullLow(uint8_t pin) {
    digitalWrite(pin, LOW); pinMode(pin, OUTPUT);
  }
  bool raiseClock() {
    release(scl);
    uint32_t start = micros();
    while (digitalRead(scl) == LOW)
      if ((uint32_t)(micros() - start) >= 50000UL) return false;
    return true;
  }
  bool start() {
    release(sda);
    if (!raiseClock()) return false;
    pause();
    if (digitalRead(sda) == LOW) return false;
    pullLow(sda); pause(); pullLow(scl); pause();
    return true;
  }
  bool stop() {
    pullLow(scl); pullLow(sda); pause();
    bool ok = raiseClock(); pause(); release(sda); pause();
    return ok && digitalRead(sda) == HIGH;
  }
  bool writeByte(uint8_t value) {
    for (uint8_t bit = 0; bit < 8; ++bit) {
      if (value & 0x80) release(sda); else pullLow(sda);
      value <<= 1; pause();
      if (!raiseClock()) return false;
      pause(); pullLow(scl); pause();
    }
    release(sda); pause();
    if (!raiseClock()) return false;
    pause(); bool ack = digitalRead(sda) == LOW;
    pullLow(scl); pause();
    return ack;
  }
  bool readByte(uint8_t &value, bool last) {
    value = 0; release(sda);
    for (uint8_t bit = 0; bit < 8; ++bit) {
      pause();
      if (!raiseClock()) return false;
      pause(); value = (uint8_t)((value << 1) | (digitalRead(sda) == HIGH ? 1 : 0));
      pullLow(scl); pause();
    }
    if (last) release(sda); else pullLow(sda); // NACK byte cuoi.
    pause();
    if (!raiseClock()) return false;
    pause(); pullLow(scl); pause(); release(sda);
    return true;
  }
public:
  SoftI2CMaster(uint8_t dataPin, uint8_t clockPin) : sda(dataPin), scl(clockPin) {}
  void begin() { release(sda); release(scl); }
  // Chi phuc hoi khi bus khong duoc bo nao khac dung lam master.
  bool recover() {
    release(sda);
    for (uint8_t i = 0; i < 9 && digitalRead(sda) == LOW; ++i) {
      pullLow(scl); pause();
      if (!raiseClock()) { release(scl); return false; }
      pause();
    }
    return stop();
  }
  bool writeTo(uint8_t address, const uint8_t *bytes, size_t size) {
    if (!start()) { recover(); return false; }
    bool ok = writeByte((uint8_t)(address << 1));
    for (size_t i = 0; i < size && ok; ++i) ok = writeByte(bytes[i]);
    bool ended = stop(); return ok && ended;
  }
  bool readFrom(uint8_t address, uint8_t *bytes, size_t size) {
    if (!size || !start()) { recover(); return false; }
    bool ok = writeByte((uint8_t)((address << 1) | 1));
    for (size_t i = 0; i < size && ok; ++i) ok = readByte(bytes[i], i + 1 == size);
    bool ended = stop(); return ok && ended;
  }
};

class Application {
  enum { DHT_DATA = 2, LED_OUT = 8, PEER_SDA = 10, PEER_SCL = 11 };
  DHT dht;
  SoftI2CMaster peer;
  hd44780_I2Cexp lcd;
  I2CProtocol::Status state;
  bool lcdOK, connected;
  uint32_t lastMeasurement, lastExchange, lastGood, lastDisplay;
  char previousRows[2][17];

  void measureIfDue(uint32_t now) {
    if ((uint32_t)(now - lastMeasurement) < 2500) return;
    lastMeasurement = now;
    // UNO la master: khong giao dich voi ESP trong luc doc DHT.
    float h = dht.readHumidity(), t = dht.readTemperature();
    state.sampled = true;
    state.sensorOK = !isnan(t) && !isnan(h) && t >= 0 && t <= 50 && h >= 0 && h <= 100;
    state.temperature10 = state.sensorOK ? (uint16_t)(t * 10.0f + 0.5f) : 0;
    state.humidity10 = state.sensorOK ? (uint16_t)(h * 10.0f + 0.5f) : 0;
    ++state.sampleCounter;
    Serial.print(F("DHT=")); Serial.print(state.sensorOK ? F("OK T10=") : F("ERR T10="));
    Serial.print(state.temperature10); Serial.print(F(" H10=")); Serial.println(state.humidity10);
  }
  void exchangeIfDue(uint32_t now) {
    if ((uint32_t)(now - lastExchange) < 200) return;
    lastExchange = now;
    uint8_t sensorBytes[I2CProtocol::FRAME_SIZE], commandBytes[I2CProtocol::FRAME_SIZE];
    if (!I2CProtocol::encodeStatus(state, sensorBytes)) return;
    if (!peer.writeTo(I2CProtocol::ESP_ADDRESS, sensorBytes, sizeof(sensorBytes))) return;
    delay(2); // Bus da STOP; cho task ESP xu ly ban tin vua nhan.
    I2CProtocol::Command cmd;
    if (!peer.readFrom(I2CProtocol::ESP_ADDRESS, commandBytes, sizeof(commandBytes)) ||
        !I2CProtocol::decodeCommand(commandBytes, sizeof(commandBytes), cmd)) return;
    connected = true; lastGood = millis();
    bool changed = state.led != cmd.led || state.sequence != cmd.sequence;
    state.led = cmd.led; state.sequence = cmd.sequence;
    // DAT 0/1 thay vi dao trang thai: doc/gap lai lenh khong dao den them.
    digitalWrite(LED_OUT, state.led ? HIGH : LOW);
    digitalWrite(LED_BUILTIN, state.led ? HIGH : LOW);
    if (changed) {
      Serial.print(F("ESP_JSON="));
      Serial.write(commandBytes, sizeof(commandBytes));
      Serial.println();
      Serial.print(F("ESP SET LED=")); Serial.println(state.led);
    }
  }
  void row(uint8_t y, const char *text) {
    char padded[17]; memset(padded, ' ', 16); padded[16] = '\0';
    size_t n = strlen(text); if (n > 16) n = 16;
    memcpy(padded, text, n);
    if (strcmp(previousRows[y], padded) == 0) return;
    lcd.setCursor(0, y); lcd.print(padded);
    memcpy(previousRows[y], padded, sizeof(padded));
  }
  void display(uint32_t now) {
    if (!lcdOK || (uint32_t)(now - lastDisplay) < 200) return;
    lastDisplay = now;
    if (!state.sampled) row(0, "DHT11: DANG DOI");
    else if (!state.sensorOK) row(0, "DHT11: LOI DOC");
    else {
      char text[24];
      snprintf(text, sizeof(text), "T:%u.%uC H:%u.%u%%",
        (unsigned)(state.temperature10 / 10), (unsigned)(state.temperature10 % 10),
        (unsigned)(state.humidity10 / 10), (unsigned)(state.humidity10 % 10));
      row(0, text);
    }
    bool online = connected && (uint32_t)(now - lastGood) <= 2000;
    char text[24];
    snprintf(text, sizeof(text), "LED:%s ESP:%s", state.led ? "ON" : "OFF", online ? "OK" : "MAT");
    row(1, text);
  }
public:
  Application() : dht(DHT_DATA, DHT11), peer(PEER_SDA, PEER_SCL), state{},
    lcdOK(false), connected(false), lastMeasurement(0), lastExchange(0), lastGood(0),
    lastDisplay(0), previousRows{} {}
  void begin() {
    Serial.begin(115200);
    peer.begin(); // Tat pull-up 5V tren D10/D11, khong dung SoftwareSerial.
    pinMode(LED_OUT, OUTPUT); digitalWrite(LED_OUT, LOW);
    pinMode(LED_BUILTIN, OUTPUT); digitalWrite(LED_BUILTIN, LOW);
    dht.begin(); lastMeasurement = millis();
    Wire.begin(); Wire.setClock(100000); // CHI bus LCD A4/A5, muc 5V.
#if defined(WIRE_HAS_TIMEOUT)
    Wire.setWireTimeout(25000, true);
#endif
    lcdOK = lcd.begin(16, 2) == 0;
    if (lcdOK) { lcd.backlight(); row(0, "UNO SOFT I2C"); row(1, "ESP SLAVE 0x08"); }
    Serial.println(F("UNO MASTER D10/D11; LCD A4/A5; ESP=0x08; JSON READY"));
    if (!lcdOK) Serial.println(F("LCD LOI; I2C HAI BO VAN CHAY"));
  }
  void run() { measureIfDue(millis()); exchangeIfDue(millis()); display(millis()); }
};

Application app;
void setup() { app.begin(); }
void loop() { app.run(); }
