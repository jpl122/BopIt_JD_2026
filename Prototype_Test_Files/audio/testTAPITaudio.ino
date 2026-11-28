#include <Arduino.h>
#include <Wire.h>
#include <DFRobotDFPlayerMini.h>

// ESP32-S3 pins
constexpr int START_PIN = 5;
constexpr int SDA_PIN = 8;
constexpr int SCL_PIN = 9;
constexpr int AUDIO_RX = 10;  // ESP32 receives from DFPlayer TX
constexpr int AUDIO_TX = 11;  // ESP32 sends to DFPlayer RX

// MPR121 settings from the piano test
constexpr uint8_t MPR_ADDR = 0x5A;
constexpr int NUM_PADS = 12;
constexpr int TOUCH_THRESHOLD = 10;
constexpr int RELEASE_THRESHOLD = 5;

// DFPlayer tracks in the microSD card's /mp3 folder
constexpr int TAP_IT_TRACK = 13;
constexpr int TIMEOUT_TRACK = 17;
constexpr int VOLUME = 10;

constexpr unsigned long ROUND_TIME_MS = 3000;
constexpr unsigned long NOTE_TIME_MS = 1000;

const char* const noteNames[NUM_PADS] = {
  "F4", "F#4", "G4", "G#4", "A4", "A#4",
  "B4", "C5", "C#5", "D5", "D#5", "E5"
};

HardwareSerial audioSerial(1);
DFRobotDFPlayerMini player;

bool gameActive = false;
unsigned int score = 0;

// ---------- MPR121 communication ----------

bool writeRegister(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(MPR_ADDR);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

bool readRegisters(uint8_t reg, uint8_t* data, size_t count) {
  Wire.beginTransmission(MPR_ADDR);
  Wire.write(reg);

  if (Wire.endTransmission(false) != 0) {
    return false;
  }

  if (Wire.requestFrom(MPR_ADDR, count) != count) {
    return false;
  }

  for (size_t i = 0; i < count; i++) {
    data[i] = Wire.read();
  }
  return true;
}

bool initializeMPR121() {
  if (!writeRegister(0x80, 0x63)) return false;  // Soft reset
  delay(10);
  if (!writeRegister(0x5E, 0x00)) return false;  // Stop before configuring

  // Baseline filter settings from testPianoAudio.ino
  const uint8_t filters[][2] = {
    {0x2B, 0x01}, {0x2C, 0x01}, {0x2D, 0x0E}, {0x2E, 0x00},
    {0x2F, 0x01}, {0x30, 0x05}, {0x31, 0x01}, {0x32, 0x01},
    {0x33, 0x00}, {0x34, 0x00}, {0x35, 0x00}
  };

  for (const auto& setting : filters) {
    if (!writeRegister(setting[0], setting[1])) return false;
  }

  for (int pad = 0; pad < NUM_PADS; pad++) {
    if (!writeRegister(0x41 + 2 * pad, 12)) return false;
    if (!writeRegister(0x42 + 2 * pad, 6)) return false;
  }

  if (!writeRegister(0x5B, 0x00)) return false;
  if (!writeRegister(0x5C, 0x10)) return false;
  if (!writeRegister(0x5D, 0x20)) return false;
  if (!writeRegister(0x5E, 0x8C)) return false;  // Enable E0–E11

  delay(400);
  return true;
}

// Each electrode has a 10-bit filtered reading and an 8-bit baseline.
bool readPadDeltas(int deltas[NUM_PADS]) {
  uint8_t filtered[2 * NUM_PADS];
  uint8_t baseline[NUM_PADS];

  if (!readRegisters(0x04, filtered, sizeof(filtered))) return false;
  if (!readRegisters(0x1E, baseline, sizeof(baseline))) return false;

  for (int pad = 0; pad < NUM_PADS; pad++) {
    int reading = filtered[2 * pad] |
                  ((filtered[2 * pad + 1] & 0x03) << 8);
    deltas[pad] = (baseline[pad] << 2) - reading;
  }
  return true;
}

// Require two clear scans before issuing the next cue.
bool waitForPadsReleased() {
  int clearScans = 0;

  while (clearScans < 2) {
    int deltas[NUM_PADS];
    if (!readPadDeltas(deltas)) return false;

    bool allReleased = true;
    for (int pad = 0; pad < NUM_PADS; pad++) {
      if (deltas[pad] > RELEASE_THRESHOLD) {
        allReleased = false;
        break;
      }
    }

    clearScans = allReleased ? clearScans + 1 : 0;
    delay(10);
  }
  return true;
}

// Return E0–E11 for a tap, -1 for timeout, or -2 for a sensor error.
int waitForTap() {
  bool touchedLastScan[NUM_PADS] = {};
  unsigned long startTime = millis();

  while (millis() - startTime < ROUND_TIME_MS) {
    int deltas[NUM_PADS];
    if (!readPadDeltas(deltas)) return -2;

    for (int pad = 0; pad < NUM_PADS; pad++) {
      bool touched = deltas[pad] >= TOUCH_THRESHOLD;
      if (touched && touchedLastScan[pad]) return pad;
      touchedLastScan[pad] = touched;
    }

    delay(10);
  }
  return -1;
}

// ---------- Game ----------

void endOnSensorError() {
  gameActive = false;
  Serial.println("MPR121 read failed. Check SDA, SCL, power, and ground.");
  Serial.println("Press START to retry.");
}

void setup() {
  Serial.begin(115200);
  pinMode(START_PIN, INPUT_PULLUP);
  delay(1000);

  Serial.println("DJ BOP-IT: TAP IT game");
  Serial.println("Keep fingers off the pads during startup.");

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);
  Wire.setTimeOut(50);

  if (!initializeMPR121()) {
    Serial.println("MPR121 initialization failed. Check wiring and reset.");
    while (true) delay(1000);
  }
  Serial.println("MPR121 connected.");

  audioSerial.begin(9600, SERIAL_8N1, AUDIO_RX, AUDIO_TX);
  delay(1500);

  if (!player.begin(audioSerial)) {
    Serial.println("DFPlayer initialization failed. Check card and reset.");
    while (true) delay(1000);
  }

  player.volume(VOLUME);
  Serial.println("DFPlayer connected. Press START to play.");
}

void loop() {
  if (!gameActive) {
    if (digitalRead(START_PIN) == HIGH) {
      delay(5);
      return;
    }

    delay(25);  // Debounce the button press
    if (digitalRead(START_PIN) == HIGH) return;

    while (digitalRead(START_PIN) == LOW) delay(5);

    score = 0;
    gameActive = true;
    Serial.println("GAME STARTED! Score: 0");
  }

  if (!waitForPadsReleased()) {
    endOnSensorError();
    return;
  }

  Serial.println("TAP IT!");
  player.playMp3Folder(TAP_IT_TRACK);
  int pad = waitForTap();

  if (pad == -2) {
    endOnSensorError();
    return;
  }

  if (pad == -1) {
    player.playMp3Folder(TIMEOUT_TRACK);
    Serial.print("TIMEOUT. Final score: ");
    Serial.println(score);
    Serial.println("Press START to play again.");
    gameActive = false;
    return;
  }

  int track = pad + 1;  // E0 → track 1, E11 → track 12
  player.playMp3Folder(track);
  score++;

  Serial.print("E");
  Serial.print(pad);
  Serial.print(" | Note: ");
  Serial.print(noteNames[pad]);
  Serial.print(" | Score: ");
  Serial.println(score);

  delay(NOTE_TIME_MS);
}
