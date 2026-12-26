/*
 * TENS Stimulator v3.2 - OLED 1.3" SH1106 I2C Edition
 * RAM-optimized: semua string di Flash (PROGMEM / F())
 * Library: U8g2 (install via Library Manager)
 *
 * Wiring OLED SH1106 I2C:
 *   VCC  → 3.3V atau 5V
 *   GND  → GND
 *   SDA  → A4 (Arduino Uno)
 *   SCL  → A5 (Arduino Uno)
 *   I2C Address default: 0x3C
 *
 * Pin Mapping:
 *   SW1 (Naik)       = D11
 *   SW2 (Turun)      = D10
 *   SW3 (OK/Lanjut)  = D9
 *   SW4 (Back/Stop)  = D8
 *   BUZZER           = D12
 *   OUT (TENS)       = D6
 */

#include <Arduino.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <avr/pgmspace.h>

// ---- OLED SH1106 128x64 I2C ----
// U8G2_SH1106_128X64_NONAME_1_HW_I2C: mode "1" = page buffer (~26 byte RAM)
// Alamat I2C 0x3C (default). Ganti 0x3D jika perlu.
U8G2_SH1106_128X64_NONAME_1_HW_I2C oled(U8G2_R0, /* reset=*/ U8X8_PIN_NONE);

// ---- Pin ----
#define SW1_PIN     11
#define SW2_PIN     10
#define SW3_PIN      9
#define SW4_PIN      8
#define BUZZER_PIN  12
#define OUT_PIN      6

// ============================================================
// STATE MACHINE
// ============================================================
enum ProgramState : uint8_t {
  STARTUP, SELECT_FREQ, SELECT_INTENSITY,
  SELECT_TIMER, CONFIRM, RUNNING, DONE, EMERGENCY_STOP
};
ProgramState currentState = STARTUP;

// ============================================================
// PRESET FREKUENSI - PROGMEM
// ============================================================
const char lbl0[] PROGMEM = "PIJAT";
const char lbl1[] PROGMEM = "TERAPI";
const char lbl2[] PROGMEM = "PULIH";
const char lbl3[] PROGMEM = "RILEKS";

const char sns0[] PROGMEM = "Tusuk Perlahan";
const char sns1[] PROGMEM = "Dalam & Kuat";
const char sns2[] PROGMEM = "Getaran Sedang";
const char sns3[] PROGMEM = "Getaran Halus";

const char use0[] PROGMEM = "Simulasi Pijat";
const char use1[] PROGMEM = "Nyeri Otot";
const char use2[] PROGMEM = "Pasca Olahraga";
const char use3[] PROGMEM = "Relaksasi";

struct FreqPreset {
  const char* label;
  const char* sensation;
  const char* usage;
  uint8_t     freqHz;
};

const FreqPreset freqPresets[4] PROGMEM = {
  {lbl0, sns0, use0,  5},
  {lbl1, sns1, use1, 40},
  {lbl2, sns2, use2, 60},
  {lbl3, sns3, use3, 80}
};

char pgmBuf[17];  // shared buffer baca PROGMEM string

void readLabel(uint8_t idx, char* buf) {
  strcpy_P(buf, (const char*)pgm_read_word(&freqPresets[idx].label));
}
void readSensation(uint8_t idx, char* buf) {
  strcpy_P(buf, (const char*)pgm_read_word(&freqPresets[idx].sensation));
}
void readUsage(uint8_t idx, char* buf) {
  strcpy_P(buf, (const char*)pgm_read_word(&freqPresets[idx].usage));
}
uint8_t readFreqHz(uint8_t idx) {
  return pgm_read_byte(&freqPresets[idx].freqHz);
}

uint8_t freqIndex = 3;  // Default: RILEKS 80Hz

// ============================================================
// PARAMETER TENS
// ============================================================
#define MAX_INTENSITY 8
#define MIN_INTENSITY 1
uint8_t intensityLevel = 5;

int getPulseWidth(uint8_t level) {
  return map(level, MIN_INTENSITY, MAX_INTENSITY, 50, 200);
}
unsigned long getPeriodMs() {
  return 1000UL / readFreqHz(freqIndex);
}

// ============================================================
// TIMER OPTIONS - PROGMEM
// ============================================================
const uint16_t TIMER_OPTIONS[11] PROGMEM = {
  30, 60, 120, 180, 240, 300, 360, 420, 480, 540, 600
};
uint8_t timeIndex = 0;

uint16_t getTimerSec(uint8_t idx) {
  return pgm_read_word(&TIMER_OPTIONS[idx]);
}

// ============================================================
// VARIABEL TIMING
// ============================================================
unsigned long timerStartMillis  = 0;
unsigned long selectedDuration  = 0;
unsigned long buzzerStartMillis = 0;
unsigned long lastBeepMillis    = 0;
bool          beepState         = false;

#define BUZZER_DONE_MS      5000UL
#define BUZZER_EMERGENCY_MS 3000UL
#define BEEP_INTERVAL        250UL

bool          rampDone        = false;
uint8_t       rampLevel       = 1;
unsigned long rampStartMillis = 0;
#define RAMP_STEP_MS 400UL

unsigned long lastOLEDUpdate  = 0;
#define OLED_INTERVAL 500UL

unsigned long lastPulseMillis = 0;

// ============================================================
// DEBOUNCE
// ============================================================
unsigned long lastPress[4] = {0, 0, 0, 0};
#define DEBOUNCE 200UL

bool btnPressed(uint8_t pin, uint8_t idx) {
  if (digitalRead(pin) == LOW) {
    unsigned long now = millis();
    if (now - lastPress[idx] > DEBOUNCE) {
      lastPress[idx] = now;
      return true;
    }
  }
  return false;
}

// ============================================================
// HELPER: tulis MM:SS ke buffer char
// ============================================================
void fmtMMSS(char* buf, uint16_t sec) {
  uint8_t mm = sec / 60;
  uint8_t ss = sec % 60;
  buf[0] = '0' + mm / 10;
  buf[1] = '0' + mm % 10;
  buf[2] = ':';
  buf[3] = '0' + ss / 10;
  buf[4] = '0' + ss % 10;
  buf[5] = '\0';
}

// ============================================================
// HELPER: gambar garis horizontal pemisah
// ============================================================
void drawHLine(uint8_t y) {
  oled.drawHLine(0, y, 128);
}

// ============================================================
// HELPER: gambar bar intensitas (progress bar pixel)
// level 1-8, x,y = posisi kiri atas, w = lebar total, h = tinggi
// ============================================================
void drawBar(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t level) {
  oled.drawFrame(x, y, w, h);
  int filled = map(level, MIN_INTENSITY, MAX_INTENSITY, 0, w - 4);
  if (filled > 0)
    oled.drawBox(x + 2, y + 2, filled, h - 4);
}

// ============================================================
// FUNGSI TAMPILAN OLED SH1106 128x64
// Menggunakan U8g2 page-buffer mode (firstPage / nextPage loop)
// Font yang dipakai:
//   u8g2_font_6x10_tf        → teks kecil standar  (6x10 px)
//   u8g2_font_10x20_tf       → teks sedang          (10x20 px)
//   u8g2_font_logisoso28_tf  → angka besar countdown (variabel lebar)
// ============================================================

// ---- STARTUP ----
void displayStartup() {
  // Layar 1: judul
  oled.firstPage();
  do {
    oled.setFont(u8g2_font_10x20_tf);
    oled.drawStr(4, 22, "TENS");
    oled.drawStr(50, 22, "Stimulator");

    oled.setFont(u8g2_font_6x10_tf);
    oled.drawHLine(0, 28, 128);
    oled.drawStr(14, 42, "ALAT TERAPI EMS");
    oled.drawStr(32, 56, "v3.2 - I2C");
  } while (oled.nextPage());
  delay(2500);

  // Layar 2: siap
  oled.firstPage();
  do {
    oled.setFont(u8g2_font_10x20_tf);
    oled.drawStr(8, 28, "Siap Pakai");
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(22, 50, "Tekan OK...");
  } while (oled.nextPage());
  delay(1500);
}

// ---- SELECT_FREQ ----
// Baris: [Header] | Label + Hz | Sensasi | Usage | Hint
void showSelectFreq(bool showUsage) {
  readLabel(freqIndex, pgmBuf);
  char hzBuf[8];
  uint8_t hz = readFreqHz(freqIndex);
  itoa(hz, hzBuf, 10);

  char snsBuf[17];
  if (showUsage) readUsage(freqIndex, snsBuf);
  else           readSensation(freqIndex, snsBuf);

  oled.firstPage();
  do {
    // Header
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawBox(0, 0, 128, 13);
    oled.setDrawColor(0);
    oled.drawStr(2, 10, "Pilih Mode Frekuensi");
    oled.setDrawColor(1);

    // Label besar + Hz
    oled.setFont(u8g2_font_10x20_tf);
    oled.drawStr(2, 32, pgmBuf);
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(70, 26, hzBuf);
    oled.drawStr(70 + strlen(hzBuf) * 6, 26, "Hz");

    // Sensasi / Usage (bergantian)
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(2, 44, snsBuf);

    // Hint
    drawHLine(50);
    oled.drawStr(0, 62, "^v=Pilih  OK=Lanjut");
  } while (oled.nextPage());
}

// ---- SELECT_INTENSITY ----
void showSelectIntensity() {
  char lvBuf[6];
  snprintf(lvBuf, sizeof(lvBuf), "%d/%d", intensityLevel, MAX_INTENSITY);

  oled.firstPage();
  do {
    // Header
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawBox(0, 0, 128, 13);
    oled.setDrawColor(0);
    oled.drawStr(14, 10, "Atur Intensitas");
    oled.setDrawColor(1);

    // Angka level besar
    oled.setFont(u8g2_font_logisoso28_tf);
    oled.drawStr(4, 46, lvBuf);

    // Progress bar
    drawBar(0, 50, 128, 12, intensityLevel);

    // Hint
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(0, 63, "^v=Atur  OK=Lanjut  B=Back");
  } while (oled.nextPage());
}

// ---- SELECT_TIMER ----
void showSelectTimer() {
  char tBuf[6];
  fmtMMSS(tBuf, getTimerSec(timeIndex));

  oled.firstPage();
  do {
    // Header
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawBox(0, 0, 128, 13);
    oled.setDrawColor(0);
    oled.drawStr(20, 10, "Durasi Terapi");
    oled.setDrawColor(1);

    // Countdown besar tengah
    oled.setFont(u8g2_font_logisoso28_tf);
    uint8_t tw = oled.getStrWidth(tBuf);
    oled.drawStr((128 - tw) / 2, 50, tBuf);

    // Hint
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(0, 63, "^v=Pilih  OK=Lanjut  B=Back");
  } while (oled.nextPage());
}

// ---- CONFIRM ----
void showConfirm() {
  readLabel(freqIndex, pgmBuf);
  char hzBuf[5]; itoa(readFreqHz(freqIndex), hzBuf, 10);
  char lvBuf[3]; itoa(intensityLevel, lvBuf, 10);
  char tBuf[6];  fmtMMSS(tBuf, getTimerSec(timeIndex));

  oled.firstPage();
  do {
    // Header
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawBox(0, 0, 128, 13);
    oled.setDrawColor(0);
    oled.drawStr(22, 10, "Konfirmasi");
    oled.setDrawColor(1);

    // Baris info
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(0,  26, "Mode  :"); oled.drawStr(48, 26, pgmBuf);
    oled.drawStr(80, 26, hzBuf); oled.drawStr(80 + strlen(hzBuf)*6, 26, "Hz");

    oled.drawStr(0,  38, "Level :"); oled.drawStr(48, 38, lvBuf);
    oled.drawStr(0,  50, "Waktu :"); oled.drawStr(48, 50, tBuf);

    // Hint
    drawHLine(53);
    oled.drawStr(0, 63, "OK=Mulai    B=Batal");
  } while (oled.nextPage());
}

// ---- RUNNING ----
void showRunning(unsigned long remainSec) {
  readLabel(freqIndex, pgmBuf);
  char tBuf[6]; fmtMMSS(tBuf, (uint16_t)remainSec);
  char hzBuf[5]; itoa(readFreqHz(freqIndex), hzBuf, 10);

  uint8_t dispLevel = rampDone ? intensityLevel : rampLevel;
  char lvBuf[5]; itoa(dispLevel, lvBuf, 10);

  oled.firstPage();
  do {
    // Header: mode + hz + level
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawBox(0, 0, 128, 13);
    oled.setDrawColor(0);
    oled.drawStr(2, 10, pgmBuf);
    // Hz
    uint8_t lx = strlen(pgmBuf) * 6 + 8;
    oled.drawStr(lx, 10, hzBuf);
    oled.drawStr(lx + strlen(hzBuf)*6, 10, "Hz");
    // Level
    oled.drawStr(100, 10, "Lv:");
    oled.drawStr(118, 10, lvBuf);
    oled.setDrawColor(1);

    // Ramp indicator
    if (!rampDone) {
      oled.setFont(u8g2_font_6x10_tf);
      oled.drawStr(0, 26, "Ramp-up...");
    }

    // Countdown besar
    oled.setFont(u8g2_font_logisoso28_tf);
    uint8_t tw = oled.getStrWidth(tBuf);
    oled.drawStr((128 - tw) / 2, 52, tBuf);

    // Progress bar durasi
    unsigned long elapsed = millis() - timerStartMillis;
    uint8_t prog = (uint8_t)map(
      min(elapsed, selectedDuration * 1000UL),
      0, selectedDuration * 1000UL, 0, 124
    );
    oled.drawFrame(0, 54, 128, 8);
    if (prog > 0) oled.drawBox(2, 56, prog, 4);

    // Hint
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(34, 64, "B=STOP");
  } while (oled.nextPage());
}

// ---- DONE ----
void showDone() {
  oled.firstPage();
  do {
    oled.setFont(u8g2_font_10x20_tf);
    oled.drawStr(10, 28, "SELESAI!");
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawHLine(0, 32, 128);
    oled.drawStr(14, 48, "Terima Kasih!");
    oled.drawStr(8, 62, "Terapi telah selesai");
  } while (oled.nextPage());
}

// ---- EMERGENCY STOP ----
void showEmergency() {
  oled.firstPage();
  do {
    // Kotak border tebal
    oled.drawFrame(0, 0, 128, 64);
    oled.drawFrame(2, 2, 124, 60);

    oled.setFont(u8g2_font_10x20_tf);
    oled.drawStr(6, 24, "EMERGENCY");
    oled.drawStr(20, 46, "STOP!");

    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(22, 60, "Dihentikan!");
  } while (oled.nextPage());
}

// ---- HOME SCREEN ----
void showHomeScreen() {
  oled.firstPage();
  do {
    oled.setFont(u8g2_font_10x20_tf);
    oled.drawStr(4, 28, "TENS");
    oled.drawStr(50, 28, "Stimulator");
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawHLine(0, 32, 128);
    oled.drawStr(32, 48, "EMS Terapi");
  } while (oled.nextPage());
  delay(2000);
}

// ============================================================
// GENERATE PULSA TENS (non-blocking)
// ============================================================
void generatePulse(uint8_t level) {
  unsigned long now = millis();
  if (now - lastPulseMillis >= getPeriodMs()) {
    lastPulseMillis = now;
    digitalWrite(OUT_PIN, HIGH);
    delayMicroseconds(getPulseWidth(level));
    digitalWrite(OUT_PIN, LOW);
  }
}

// ============================================================
// SETUP
// ============================================================
void setup() {
  pinMode(SW1_PIN,    INPUT_PULLUP);
  pinMode(SW2_PIN,    INPUT_PULLUP);
  pinMode(SW3_PIN,    INPUT_PULLUP);
  pinMode(SW4_PIN,    INPUT_PULLUP);
  pinMode(OUT_PIN,    OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);

  digitalWrite(OUT_PIN,    LOW);
  digitalWrite(BUZZER_PIN, LOW);

  Wire.begin();
  oled.begin();
  oled.setContrast(200);  // OLED SH1106: kontras 0-255, ~200 bagus
  oled.clearBuffer();

  Serial.begin(9600);
  Serial.println(F("=== TENS v3.2 SH1106 OLED ==="));

  currentState = STARTUP;
}

unsigned long freqInfoMillis = 0;
bool          showUsageInfo  = false;

// ============================================================
// LOOP
// ============================================================
void loop() {

  // STARTUP
  if (currentState == STARTUP) {
    displayStartup();
    currentState   = SELECT_FREQ;
    freqInfoMillis = millis();
    showUsageInfo  = false;
    showSelectFreq(false);
    Serial.println(F("[STATE] -> SELECT_FREQ"));
  }

  // SELECT_FREQ
  else if (currentState == SELECT_FREQ) {
    // Rotasi info sensasi <-> usage tiap 2 detik
    if (millis() - freqInfoMillis >= 2000) {
      freqInfoMillis = millis();
      showUsageInfo  = !showUsageInfo;
      showSelectFreq(showUsageInfo);
    }
    if (btnPressed(SW1_PIN, 0)) {
      freqIndex = (freqIndex + 1) % 4;
      showUsageInfo = false; freqInfoMillis = millis();
      showSelectFreq(false);
      Serial.print(F("[SW1] Freq:")); Serial.println(readFreqHz(freqIndex));
    }
    if (btnPressed(SW2_PIN, 1)) {
      freqIndex = (freqIndex - 1 + 4) % 4;
      showUsageInfo = false; freqInfoMillis = millis();
      showSelectFreq(false);
      Serial.print(F("[SW2] Freq:")); Serial.println(readFreqHz(freqIndex));
    }
    if (btnPressed(SW3_PIN, 2)) {
      currentState = SELECT_INTENSITY;
      showSelectIntensity();
      Serial.println(F("[SW3] -> SELECT_INTENSITY"));
    }
  }

  // SELECT_INTENSITY
  else if (currentState == SELECT_INTENSITY) {
    if (btnPressed(SW1_PIN, 0)) {
      if (intensityLevel < MAX_INTENSITY) intensityLevel++;
      showSelectIntensity();
    }
    if (btnPressed(SW2_PIN, 1)) {
      if (intensityLevel > MIN_INTENSITY) intensityLevel--;
      showSelectIntensity();
    }
    if (btnPressed(SW3_PIN, 2)) {
      currentState = SELECT_TIMER; timeIndex = 0;
      showSelectTimer();
      Serial.println(F("[SW3] -> SELECT_TIMER"));
    }
    if (btnPressed(SW4_PIN, 3)) {
      currentState = SELECT_FREQ;
      showUsageInfo = false; freqInfoMillis = millis();
      showSelectFreq(false);
      Serial.println(F("[SW4] <- SELECT_FREQ"));
    }
  }

  // SELECT_TIMER
  else if (currentState == SELECT_TIMER) {
    if (btnPressed(SW1_PIN, 0)) {
      timeIndex = (timeIndex + 1) % 11;
      showSelectTimer();
    }
    if (btnPressed(SW2_PIN, 1)) {
      timeIndex = (timeIndex - 1 + 11) % 11;
      showSelectTimer();
    }
    if (btnPressed(SW3_PIN, 2)) {
      currentState = CONFIRM;
      showConfirm();
      Serial.println(F("[SW3] -> CONFIRM"));
    }
    if (btnPressed(SW4_PIN, 3)) {
      currentState = SELECT_INTENSITY;
      showSelectIntensity();
      Serial.println(F("[SW4] <- SELECT_INTENSITY"));
    }
  }

  // CONFIRM
  else if (currentState == CONFIRM) {
    if (btnPressed(SW3_PIN, 2)) {
      selectedDuration = getTimerSec(timeIndex);
      timerStartMillis = millis();
      lastPulseMillis  = millis();
      rampDone         = false;
      rampLevel        = 1;
      rampStartMillis  = millis();
      currentState     = RUNNING;
      Serial.println(F("=== MULAI TERAPI ==="));
    }
    if (btnPressed(SW4_PIN, 3)) {
      currentState = SELECT_TIMER;
      showSelectTimer();
      Serial.println(F("[SW4] Batal -> SELECT_TIMER"));
    }
  }

  // RUNNING
  else if (currentState == RUNNING) {
    unsigned long elapsed   = millis() - timerStartMillis;
    unsigned long remainSec = (selectedDuration * 1000UL > elapsed)
                              ? (selectedDuration * 1000UL - elapsed) / 1000UL : 0;

    // Ramp-up
    if (!rampDone) {
      if (millis() - rampStartMillis >= RAMP_STEP_MS) {
        rampStartMillis = millis();
        rampLevel++;
        if (rampLevel >= intensityLevel) {
          rampLevel = intensityLevel; rampDone = true;
          Serial.println(F("[RAMP] Selesai."));
        }
      }
      generatePulse(rampLevel);
    } else {
      generatePulse(intensityLevel);
    }

    // Update OLED tiap 500ms
    if (millis() - lastOLEDUpdate >= OLED_INTERVAL) {
      lastOLEDUpdate = millis();
      showRunning(remainSec);
    }

    // Emergency Stop
    if (btnPressed(SW4_PIN, 3)) {
      digitalWrite(OUT_PIN, LOW);
      showEmergency();
      buzzerStartMillis = millis();
      lastBeepMillis    = millis();
      beepState         = true;
      digitalWrite(BUZZER_PIN, HIGH);
      currentState      = EMERGENCY_STOP;
      Serial.println(F("[SW4] !!! EMERGENCY STOP !!!"));
    }
    // Waktu habis
    else if (elapsed >= selectedDuration * 1000UL) {
      digitalWrite(OUT_PIN, LOW);
      showDone();
      buzzerStartMillis = millis();
      digitalWrite(BUZZER_PIN, HIGH);
      currentState = DONE;
      Serial.println(F("[AUTO] -> DONE"));
    }
  }

  // DONE: buzzer 5 detik
  else if (currentState == DONE) {
    if (millis() - buzzerStartMillis >= BUZZER_DONE_MS) {
      digitalWrite(BUZZER_PIN, LOW);
      showHomeScreen();
      freqIndex = 3; intensityLevel = 5; timeIndex = 0;
      currentState = SELECT_FREQ;
      showUsageInfo = false; freqInfoMillis = millis();
      showSelectFreq(false);
      Serial.println(F("[DONE] Reset -> SELECT_FREQ"));
    }
  }

  // EMERGENCY_STOP: buzzer bip-bip 3 detik
  else if (currentState == EMERGENCY_STOP) {
    unsigned long now = millis();
    if (now - buzzerStartMillis < BUZZER_EMERGENCY_MS) {
      if (now - lastBeepMillis >= BEEP_INTERVAL) {
        lastBeepMillis = now;
        beepState = !beepState;
        digitalWrite(BUZZER_PIN, beepState ? HIGH : LOW);
      }
    } else {
      digitalWrite(BUZZER_PIN, LOW);
      showHomeScreen();
      freqIndex = 3; intensityLevel = 5; timeIndex = 0;
      currentState = SELECT_FREQ;
      showUsageInfo = false; freqInfoMillis = millis();
      showSelectFreq(false);
      Serial.println(F("[EMERGENCY] Reset -> SELECT_FREQ"));
    }
  }
}