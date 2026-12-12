// ==========================================
// GPS-Tacho fuer Simson S51
// Version 1.0.3 (10.12.2026)
// Hardware: ESP32-2424S012C (ESP32-C3, GC9A01 240x240, CST816S)
//           ATGM336H an UART0 (GPIO20 = RX, GPIO21 = TX)
// WICHTIG: In der Arduino IDE "USB CDC On Boot" aktivieren,
//          sonst ist Serial derselbe UART0 wie das GPS-Modul.
// ==========================================

#include <LovyanGFX.hpp>
#include <TinyGPSPlus.h>
#include <Preferences.h>
#include <math.h>

#define GPS_DEBUG_ECHO 0   // 1 = NMEA-Saetze im Seriellen Monitor anzeigen
#define GPS_DEBUG_LOG  1   // 1 = 1x pro Sekunde Diagnosezeile (Zeichen/s, Checksum-Fehler, Speed-Alter)

// ==========================================
// 1. DISPLAY KONFIGURATION (ESP32-2424S012C)
// ==========================================
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_GC9A01  _panel_instance;
  lgfx::Bus_SPI       _bus_instance;
  lgfx::Light_PWM     _light_instance;
  lgfx::Touch_CST816S _touch_instance;

public:
  LGFX(void) {
    {
      auto cfg = _bus_instance.config();
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read  = 16000000;
      cfg.spi_3wire  = true;
      cfg.use_lock   = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = 6;
      cfg.pin_mosi = 7;
      cfg.pin_miso = -1;
      cfg.pin_dc   = 2;
      _bus_instance.config(cfg);
      _panel_instance.setBus(&_bus_instance);
    }
    {
      auto cfg = _panel_instance.config();
      cfg.pin_cs           = 10;
      cfg.pin_rst          = 3;   // wie im funktionierenden Original; -1 ergab keine Ausgabe
      cfg.pin_busy         = -1;
      cfg.panel_width      = 240;
      cfg.panel_height     = 240;
      cfg.offset_x         = 0;
      cfg.offset_y         = 0;
      cfg.offset_rotation  = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits  = 1;
      cfg.readable         = false;
      cfg.invert           = true;
      cfg.rgb_order        = false;
      cfg.dlen_16bit       = false;
      cfg.bus_shared       = false;
      _panel_instance.config(cfg);
    }
    {
      auto cfg = _light_instance.config();
      cfg.pin_bl = 3;
      cfg.invert = false;
      cfg.freq   = 44100;
      cfg.pwm_channel = 7;
      _light_instance.config(cfg);
      _panel_instance.setLight(&_light_instance);
    }
    { // Touch CST816S
      auto cfg = _touch_instance.config();
      cfg.x_min      = 0;
      cfg.x_max      = 239;
      cfg.y_min      = 0;
      cfg.y_max      = 239;
      cfg.pin_int    = 0;
      cfg.bus_shared = false;
      cfg.offset_rotation = 0;
      cfg.i2c_port   = 0;
      cfg.i2c_addr   = 0x15;
      cfg.pin_sda    = 4;
      cfg.pin_scl    = 5;
      cfg.freq       = 400000;
      _touch_instance.config(cfg);
      _panel_instance.setTouch(&_touch_instance);
    }
    setPanel(&_panel_instance);
  }
};

LGFX tft;
LGFX_Sprite canvas(&tft);
TinyGPSPlus gps;
HardwareSerial GPS_Serial(0);
Preferences prefs;

// ==========================================
// 2. ZUSTAND, TELEMETRIE & SPEICHER
// ==========================================
const int TOTAL_PAGES = 4;
const int PIN_BUTTON = 8;  // IO8-Pad gegen GND; beim Einschalten/Flashen nicht gedrueckt halten
const int SPEED_SCALE_MAX = 120;  // Bogen-Skala 0..120 km/h (S51), Zahl darf hoeher sein
int currentPage = 0; // 0 = Tacho, 1 = Trip/Max/ODO, 2 = Fahrzeit/Schnitt/Kurs, 3 = ODO setzen

double odoKm = 0.0;
double editOdoKm = 0.0;  // Arbeitskopie auf Seite 3, wird erst per SAVE uebernommen
double tripKm = 0.0;
int maxSpeed = 0;
uint32_t movingMs = 0; // Aktive Fahrzeit in Millisekunden

// Ankerpunkt fuer die Streckenmessung: wandert nur, wenn ein Segment gezaehlt wurde
double anchorLat = 0.0;
double anchorLon = 0.0;
uint32_t anchorMs = 0;
bool hasAnchor = false;

double lastSavedOdo = 0.0;
double lastSavedTrip = 0.0;
int lastSavedMax = 0;
uint32_t lastSavedMovMs = 0;
uint32_t lastStatsSaveMs = 0;

// Touch / Swipe Tracking
bool touchActive = false;
uint16_t touchStartX = 0;
uint16_t touchStartY = 0;
uint16_t lastTouchX = 0;
uint16_t lastTouchY = 0;
uint32_t touchStartTime = 0;
uint32_t resetBannerUntil = 0;

uint32_t lastLoopMs = 0;
uint32_t lastDraw = 0;

void setPage(int page) {
  currentPage = constrain(page, 0, TOTAL_PAGES - 1);
  if (currentPage == 3) editOdoKm = odoKm;  // Edit-Seite startet immer vom echten ODO
  lastDraw = 0;
}

// ==========================================
// 3. HILFSFUNKTIONEN & ATGM336H CASIC-KONFIGURATION
// ==========================================

void saveTripStats(bool force) {
  uint32_t now = millis();
  bool changedAny = (tripKm != lastSavedTrip) ||
                    (maxSpeed != lastSavedMax) ||
                    (movingMs != lastSavedMovMs);
  bool changedEnough = (fabs(tripKm - lastSavedTrip) >= 0.02) ||
                       (maxSpeed != lastSavedMax) ||
                       (movingMs >= lastSavedMovMs + 5000) ||
                       (movingMs < lastSavedMovMs);

  // Waehrend der Fahrt hoechstens alle 30 s ins NVS schreiben,
  // beim Anhalten (force) einmal den Endstand sichern.
  if ((force && changedAny) ||
      (changedEnough && (now - lastStatsSaveMs >= 30000))) {
    prefs.putDouble("trip", tripKm);
    prefs.putInt("maxSpd", maxSpeed);
    prefs.putULong("movMs", movingMs);
    lastSavedTrip = tripKm;
    lastSavedMax = maxSpeed;
    lastSavedMovMs = movingMs;
    lastStatsSaveMs = now;
  }
}

void resetTripStats() {
  tripKm = 0.0;
  maxSpeed = 0;
  movingMs = 0;
  prefs.putDouble("trip", 0.0);
  prefs.putInt("maxSpd", 0);
  prefs.putULong("movMs", 0);
  lastSavedTrip = 0.0;
  lastSavedMax = 0;
  lastSavedMovMs = 0;
  lastStatsSaveMs = millis();
  resetBannerUntil = millis() + 1200;
  lastDraw = 0;
}

void sendCasicCmd(const char* cmdWithoutDollarAndChecksum) {
  uint8_t cs = 0;
  for (size_t i = 0; cmdWithoutDollarAndChecksum[i] != '\0'; i++) {
    cs ^= (uint8_t)cmdWithoutDollarAndChecksum[i];
  }
  GPS_Serial.print('$');
  GPS_Serial.print(cmdWithoutDollarAndChecksum);
  GPS_Serial.print('*');
  if (cs < 0x10) GPS_Serial.print('0');
  GPS_Serial.print(cs, HEX);
  GPS_Serial.print("\r\n");
}

void setAtgm336h5Hz() {
  sendCasicCmd("PCAS02,200");                    // 200 ms = 5 Hz
  delay(40);
  // Felder: GGA,GLL,GSA,GSV,RMC,VTG,ZDA,TXT.
  // RMC bei jedem Fix (5 Hz, Geschwindigkeit/Position/Zeit),
  // GGA nur bei jedem 5. Fix (1 Hz, Satelliten/HDOP/Hoehe).
  // So bleibt die Datenmenge bei ca. 400 Byte/s statt >900 Byte/s
  // und die 9600 Baud laufen nicht voll (sonst Sekunden-Verzug!).
  sendCasicCmd("PCAS03,5,0,0,0,1,0,0,0");
  delay(40);
}

void getGermanTime(int &hour, int &minute) {
  // Nur frische Zeit anzeigen, keine stehengebliebenen Werte nach Fix-Verlust
  if (!gps.time.isValid() || !gps.date.isValid() ||
      gps.time.age() > 2000 || gps.date.age() > 2000) {
    hour = -1;
    minute = -1;
    return;
  }
  int y = gps.date.year();
  int m = gps.date.month();
  int d = gps.date.day();
  int h = gps.time.hour();
  minute = gps.time.minute();

  bool dst = false;
  if (m > 3 && m < 10) {
    dst = true;
  } else if (m == 3) {
    int lastSun = 31 - ((5 * y / 4 + 4) % 7);
    if (d > lastSun || (d == lastSun && h >= 1)) dst = true;
  } else if (m == 10) {
    int lastSun = 31 - ((5 * y / 4 + 1) % 7);
    if (d < lastSun || (d == lastSun && h < 1)) dst = true;
  }

  hour = (h + (dst ? 2 : 1)) % 24;
}

const char* getCompassDir(float deg) {
  static const char* dirs[] = {"N", "NO", "O", "SO", "S", "SW", "W", "NW"};
  int idx = ((int)round(deg / 45.0f)) % 8;
  if (idx < 0) idx += 8;
  return dirs[idx];
}

void formatDuration(uint32_t ms, char* out, size_t len) {
  uint32_t totalSec = ms / 1000;
  uint32_t hrs = totalSec / 3600;
  uint32_t mins = (totalSec % 3600) / 60;
  if (hrs > 0) {
    snprintf(out, len, "%luh %02lum", (unsigned long)hrs, (unsigned long)mins);
  } else {
    uint32_t secs = totalSec % 60;
    snprintf(out, len, "%02lum %02lus", (unsigned long)mins, (unsigned long)secs);
  }
}

uint16_t getStepColor(int stepStart) {
  if (stepStart < 60) {
    static const uint16_t greens[] = {0x03E0, 0x04E0, 0x05E0, 0x06E0, 0x0760, 0x07E0};
    return greens[constrain(stepStart / 10, 0, 5)];
  }
  if (stepStart < 70) return 0xFFE0;  // gelb
  if (stepStart < 80) return 0xFEA0;  // orange
  static const uint16_t reds[] = {0xF800, 0xD800, 0xB800, 0x9800};
  return reds[constrain((stepStart - 80) / 10, 0, 3)];
}

void drawSpeedArc(int speed) {
  canvas.fillArc(120, 120, 118, 104, 135, 405, 0x2104);

  int clamped = constrain(speed, 0, SPEED_SCALE_MAX);
  for (int segStart = 0; segStart < clamped; segStart += 5) {
    int segEnd = min(clamped, segStart + 5);
    float a1 = 135.0f + (segStart / (float)SPEED_SCALE_MAX) * 270.0f;
    float a2 = 135.0f + (segEnd   / (float)SPEED_SCALE_MAX) * 270.0f;
    canvas.fillArc(120, 120, 118, 104, a1, a2, getStepColor(segStart));
  }

  for (int v = 0; v <= SPEED_SCALE_MAX; v += 10) {
    float angleRad = (135.0f + (v / (float)SPEED_SCALE_MAX) * 270.0f) * DEG_TO_RAD;
    int innerR = (v % 20 == 0) ? 102 : 108;
    int x1 = 120 + cos(angleRad) * innerR;
    int y1 = 120 + sin(angleRad) * innerR;
    int x2 = 120 + cos(angleRad) * 118;
    int y2 = 120 + sin(angleRad) * 118;
    canvas.drawLine(x1, y1, x2, y2, TFT_BLACK);
  }
}

void drawPageDots(int activePage) {
  int yDot = 224;
  int spacing = 16;
  int startX = 120 - ((TOTAL_PAGES - 1) * spacing) / 2;
  for (int i = 0; i < TOTAL_PAGES; i++) {
    canvas.fillCircle(startX + i * spacing, yDot, 4, i == activePage ? 0x07FF : 0x4208);
  }
}

void handleButton() {
  static bool lastStableState = HIGH;
  static bool lastReading = HIGH;
  static uint32_t lastDebounceMs = 0;
  static uint32_t pressStartMs = 0;
  static bool longPressTriggered = false;

  uint32_t now = millis();
  bool reading = digitalRead(PIN_BUTTON);

  if (reading != lastReading) {
    lastDebounceMs = now;
    lastReading = reading;
  }

  if ((now - lastDebounceMs) > 35) {
    if (reading != lastStableState) {
      lastStableState = reading;

      if (lastStableState == LOW) {
        pressStartMs = now;
        longPressTriggered = false;
      } else {
        uint32_t heldMs = now - pressStartMs;
        if (!longPressTriggered && heldMs >= 35 && heldMs < 700) {
          setPage((currentPage + 1) % TOTAL_PAGES);
        }
      }
    }
  }

  // Trip-Reset per langem Tastendruck auf Seite 1/2
  // (alternativ per Tippen, siehe handleTouch).
  if (lastStableState == LOW && !longPressTriggered && (now - pressStartMs >= 700)) {
    if (currentPage == 1 || currentPage == 2) {
      longPressTriggered = true;
      resetTripStats();
    }
  }
}

void handleTouch() {
  uint16_t tx, ty;
  bool pressed = tft.getTouch(&tx, &ty);

  if (pressed) {
    if (!touchActive) {
      touchActive = true;
      touchStartX = tx;
      touchStartY = ty;
      touchStartTime = millis();
    }
    lastTouchX = tx;
    lastTouchY = ty;
  } else if (touchActive) {
    touchActive = false;
    int16_t dx = (int16_t)lastTouchX - (int16_t)touchStartX;
    int16_t dy = (int16_t)lastTouchY - (int16_t)touchStartY;
    uint32_t dt = millis() - touchStartTime;
    float moveDist = hypot((float)dx, (float)dy);

    if (abs(dx) >= 24 && abs(dx) > abs(dy) && dt < 1200) {
      if (dx < 0 && currentPage < TOTAL_PAGES - 1) {
        setPage(currentPage + 1);
      } else if (dx > 0 && currentPage > 0) {
        setPage(currentPage - 1);
      }
      return;
    }

    if (currentPage == 3 && moveDist <= 16.0f) {
      // Nur die Arbeitskopie aendern; ohne SAVE wird nichts uebernommen.
      if (lastTouchX >= 78 && lastTouchX <= 162 && lastTouchY >= 115 && lastTouchY <= 155) {
        odoKm = editOdoKm;
        prefs.putDouble("odo", odoKm);
        lastSavedOdo = odoKm;
        resetBannerUntil = millis() + 1200;
      } else if (lastTouchY >= 156 && lastTouchY <= 210) {
        if (lastTouchX < 120) {
          editOdoKm = max(0.0, editOdoKm - 1.0);
        } else {
          editOdoKm += 1.0;
        }
      } else if (lastTouchX < 120 && lastTouchY < 115) {
        editOdoKm = max(0.0, editOdoKm - 100.0);
      } else if (lastTouchX < 120 && lastTouchY >= 115) {
        editOdoKm = max(0.0, editOdoKm - 10.0);
      } else if (lastTouchX >= 120 && lastTouchY < 115) {
        editOdoKm += 100.0;
      } else if (lastTouchX >= 120 && lastTouchY >= 115) {
        editOdoKm += 10.0;
      }
      lastDraw = 0;
      return;
    }
    // Trip-Reset per Tippen auf Seite 1/2, wie im Original
    if ((currentPage == 1 || currentPage == 2) &&
        moveDist <= 10.0f &&
        dt >= 60 && dt <= 350) {
      resetTripStats();
    }
  }
}

void drawStartPage(int currentSpeed, int sats, bool hasFix) {
  drawSpeedArc(currentSpeed);

  canvas.setTextDatum(MC_DATUM);
  canvas.setFont(&fonts::Font2);

  canvas.setTextColor(hasFix ? 0x07E0 : 0xF800);
  char satBuf[16];
  snprintf(satBuf, sizeof(satBuf), "SAT %d", sats);
  canvas.drawString(satBuf, 86, 48);

  int hh, mm;
  getGermanTime(hh, mm);
  canvas.setTextColor(TFT_LIGHTGREY);
  char timeBuf[16];
  if (hh >= 0) snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d", hh, mm);
  else         snprintf(timeBuf, sizeof(timeBuf), "--:--");
  canvas.drawString(timeBuf, 154, 48);

  canvas.setFont(&fonts::Font8);
  canvas.setTextColor(hasFix ? TFT_WHITE : 0x7BEF);
  char speedBuf[8];
  snprintf(speedBuf, sizeof(speedBuf), "%d", currentSpeed);
  canvas.drawString(speedBuf, 120, 118);

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(0x07FF);
  canvas.drawString("km/h", 120, 166);

  canvas.setTextColor(0x7BEF);
  canvas.drawString("SWIPE >", 120, 198);

  drawPageDots(0);
}

void drawInfoPage(int sats, bool hasFix) {
  canvas.drawArc(120, 120, 118, 115, 0, 360, 0x2104);

  canvas.setTextDatum(MC_DATUM);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(0x07FF);
  canvas.drawString("ZUSATZDATEN", 120, 34);

  if (millis() < resetBannerUntil) {
    canvas.setFont(&fonts::Font4);
    canvas.setTextColor(0x07E0);
    canvas.drawString("TRIP & MAX", 120, 105);
    canvas.drawString("RESET!", 120, 135);
    drawPageDots(1);
    return;
  }

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.drawString("TRIP", 78, 62);
  canvas.setFont(&fonts::Font4);
  canvas.setTextColor(TFT_WHITE);
  char tripBuf[16];
  snprintf(tripBuf, sizeof(tripBuf), "%.1f km", tripKm);
  canvas.drawString(tripBuf, 78, 84);

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.drawString("MAX", 162, 62);
  canvas.setFont(&fonts::Font4);
  canvas.setTextColor(0xFD20);
  char maxBuf[16];
  snprintf(maxBuf, sizeof(maxBuf), "%d km/h", maxSpeed);
  canvas.drawString(maxBuf, 162, 84);

  canvas.drawFastHLine(42, 108, 156, 0x39E7);

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.drawString("GESAMT (ODO)", 120, 124);
  canvas.setFont(&fonts::Font4);
  canvas.setTextColor(TFT_WHITE);
  char odoBuf[24];
  snprintf(odoBuf, sizeof(odoBuf), "%.1f km", odoKm);
  canvas.drawString(odoBuf, 120, 148);

  canvas.drawFastHLine(42, 170, 156, 0x39E7);

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_LIGHTGREY);
  char altBuf[20];
  if (hasFix && gps.altitude.isValid() && gps.altitude.age() < 2000) {
    snprintf(altBuf, sizeof(altBuf), "%.0f m", gps.altitude.meters());
  } else {
    snprintf(altBuf, sizeof(altBuf), "--- m");
  }
  canvas.drawString(altBuf, 78, 186);

  char hdopBuf[20];
  if (hasFix && gps.hdop.isValid() && gps.hdop.age() < 2000) {
    snprintf(hdopBuf, sizeof(hdopBuf), "SAT %d / %.1f", sats, gps.hdop.hdop());
  } else {
    snprintf(hdopBuf, sizeof(hdopBuf), "SAT %d", sats);
  }
  canvas.drawString(hdopBuf, 156, 186);

  canvas.setTextColor(0x7BEF);
  canvas.drawString("TIPPEN = RESET", 120, 206);

  drawPageDots(1);
}

void drawTripStatsPage(int currentSpeed, int sats, bool hasFix) {
  canvas.drawArc(120, 120, 118, 115, 0, 360, 0x2104);

  canvas.setTextDatum(MC_DATUM);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(0x07FF);
  canvas.drawString("FAHR & KURS", 120, 34);

  if (millis() < resetBannerUntil) {
    canvas.setFont(&fonts::Font4);
    canvas.setTextColor(0x07E0);
    canvas.drawString("FAHRDATEN", 120, 105);
    canvas.drawString("RESET!", 120, 135);
    drawPageDots(2);
    return;
  }

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.drawString("FAHRZEIT", 78, 62);
  canvas.setFont(&fonts::Font4);
  canvas.setTextColor(TFT_WHITE);
  char durBuf[20];
  formatDuration(movingMs, durBuf, sizeof(durBuf));
  canvas.drawString(durBuf, 78, 84);

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.drawString("SCHNITT", 162, 62);
  canvas.setFont(&fonts::Font4);
  canvas.setTextColor(0x07E0);
  char avgBuf[20];
  if (movingMs >= 5000 && tripKm > 0.01) {
    float hours = (float)movingMs / 3600000.0f;
    snprintf(avgBuf, sizeof(avgBuf), "%.1f", tripKm / hours);
  } else {
    snprintf(avgBuf, sizeof(avgBuf), "0.0");
  }
  canvas.drawString(avgBuf, 162, 84);

  canvas.drawFastHLine(42, 108, 156, 0x39E7);

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.drawString("RICHTUNG", 120, 124);
  canvas.setFont(&fonts::Font4);
  canvas.setTextColor(0xFD20);
  char courseBuf[24];
  if (hasFix && currentSpeed >= 8 && gps.course.isValid() && gps.course.age() < 2000) {
    float deg = gps.course.deg();
    snprintf(courseBuf, sizeof(courseBuf), "%s (%.0f\xB0)", getCompassDir(deg), deg);
  } else {
    snprintf(courseBuf, sizeof(courseBuf), "---");
  }
  canvas.drawString(courseBuf, 120, 148);

  canvas.drawFastHLine(42, 170, 156, 0x39E7);

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_LIGHTGREY);
  char satLine[20];
  snprintf(satLine, sizeof(satLine), "SAT: %d", sats);
  canvas.drawString(satLine, 78, 186);

  char hdopLine[24];
  if (hasFix && gps.hdop.isValid() && gps.hdop.age() < 2000) {
    snprintf(hdopLine, sizeof(hdopLine), "HDOP %.1f", gps.hdop.hdop());
  } else {
    snprintf(hdopLine, sizeof(hdopLine), "KEIN FIX");
  }
  canvas.drawString(hdopLine, 156, 186);

  canvas.setTextColor(0x7BEF);
  canvas.drawString("TIPPEN = RESET", 120, 206);

  drawPageDots(2);
}

void drawOdoEditPage() {
  canvas.drawArc(120, 120, 118, 115, 0, 360, 0x07FF);

  canvas.setTextDatum(MC_DATUM);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(0x07FF);
  canvas.drawString("ODO EINSTELLEN", 120, 32);

  if (millis() < resetBannerUntil) {
    canvas.setFont(&fonts::Font4);
    canvas.setTextColor(0x07E0);
    canvas.drawString("ODO", 120, 96);
    canvas.drawString("GESPEICHERT!", 120, 128);
    drawPageDots(3);
    return;
  }

  canvas.setFont(&fonts::Font4);
  canvas.setTextColor(TFT_WHITE);
  char odoBuf[24];
  snprintf(odoBuf, sizeof(odoBuf), "%.0f km", editOdoKm);
  canvas.drawString(odoBuf, 120, 92);

  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(0xFD20);
  canvas.drawString("-100", 54, 64);
  canvas.drawString("-10", 54, 134);
  canvas.drawString("-1", 72, 178);

  canvas.setTextColor(0x07E0);
  canvas.drawString("+100", 186, 64);
  canvas.drawString("+10", 186, 134);
  canvas.drawString("+1", 168, 178);

  canvas.drawRoundRect(82, 119, 76, 28, 6, 0x07E0);
  canvas.setTextColor(0x07E0);
  canvas.drawString("SAVE", 120, 133);

  drawPageDots(3);
}

// ==========================================
// 4. SETUP
// ==========================================
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("GPS-Tacho Simson S51 v1.0.3 (10.12.2026)");

  pinMode(PIN_BUTTON, INPUT_PULLUP);

  // Display zuerst initialisieren und Startbild zeigen,
  // damit man sofort sieht, dass der Sketch laeuft.
  tft.init();
  tft.setRotation(0);
  tft.setBrightness(255);
  tft.fillScreen(TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setFont(&fonts::Font4);
  tft.setTextColor(0x07FF);
  tft.drawString("GPS-TACHO", 120, 105);
  tft.setFont(&fonts::Font2);
  tft.setTextColor(TFT_LIGHTGREY);
  tft.drawString("v1.0.3", 120, 135);
  Serial.println("Display initialisiert");

  GPS_Serial.setRxBufferSize(1024);  // statt 256 Byte Standard, vor begin()
  GPS_Serial.begin(9600, SERIAL_8N1, 20, 21);
  delay(300);
  setAtgm336h5Hz();
  delay(800);
  setAtgm336h5Hz();

  prefs.begin("moped-tacho", false);
  odoKm = prefs.getDouble("odo", 0.0);
  tripKm = prefs.getDouble("trip", 0.0);
  maxSpeed = prefs.getInt("maxSpd", 0);
  movingMs = prefs.getULong("movMs", 0);

  lastSavedOdo = odoKm;
  lastSavedTrip = tripKm;
  lastSavedMax = maxSpeed;
  lastSavedMovMs = movingMs;
  lastStatsSaveMs = millis();

  canvas.setColorDepth(16);
  if (!canvas.createSprite(240, 240)) {
    Serial.println("FEHLER: Sprite (240x240) konnte nicht angelegt werden!");
  }

  lastLoopMs = millis();
}

// ==========================================
// 5. MAIN LOOP
// ==========================================
void loop() {
  uint32_t now = millis();
  uint32_t dtMs = now - lastLoopMs;
  lastLoopMs = now;

  // Falls das GPS-Modul beim Start noch nicht bereit war:
  // Konfiguration nach 3 s einmalig wiederholen.
  static bool gpsConfigResent = false;
  if (!gpsConfigResent && now > 3000) {
    gpsConfigResent = true;
    setAtgm336h5Hz();
  }

  while (GPS_Serial.available() > 0) {
    char c = GPS_Serial.read();
#if GPS_DEBUG_ECHO
    Serial.write(c);
#endif
    gps.encode(c);
  }

  // Nur frische Daten zaehlen als Fix; alte Werte nach Fix-Verlust ignorieren
  int sats = (gps.satellites.isValid() && gps.satellites.age() < 2000)
               ? (int)gps.satellites.value() : 0;
  double hdopVal = (gps.hdop.isValid() && gps.hdop.age() < 2000)
                     ? gps.hdop.hdop() : 99.0;
  bool hasFix = gps.location.isValid() && (gps.location.age() < 1500) &&
                (sats >= 4) && (hdopVal < 5.0);

  handleTouch();
  handleButton();

  // Geschwindigkeitsaufbereitung wie bisher:
  // - neue GPS-Werte nur bei frischer TinyGPS++-Messung
  // - Anfahren ab ca. 3,5 km/h, Stillstand unter 2 km/h
  // - asymmetrischer Tiefpass gegen GPS-Schwankungen
  static float filteredSpeed = 0.0f;
  static bool speedActive = false;
  static uint32_t lastSpeedSampleMs = 0;
  static uint32_t previousSpeedSampleMs = 0;
  static uint32_t lowSpeedSince = 0;

  int currentSpeed = 0;
  bool newSpeedSample = gps.speed.isUpdated();

  if (newSpeedSample) {
    uint32_t sampleDt = (previousSpeedSampleMs == 0) ? 200 : (now - previousSpeedSampleMs);
    previousSpeedSampleMs = now;
    lastSpeedSampleMs = now;
    sampleDt = constrain(sampleDt, 100UL, 1000UL);

    if (hasFix && gps.speed.isValid() && hdopVal < 4.5) {
      float rawSpeed = (float)gps.speed.kmph();
      rawSpeed = constrain(rawSpeed, 0.0f, 199.0f);

      if (!speedActive) {
        if (rawSpeed >= 3.5f && hdopVal < 4.0) {
          filteredSpeed = rawSpeed;
          speedActive = true;
          lowSpeedSince = 0;
        } else {
          filteredSpeed = 0.0f;
        }
      } else {
        if (rawSpeed < 2.0f) {
          if (lowSpeedSince == 0) lowSpeedSince = now;
          if (now - lowSpeedSince >= 700) {
            filteredSpeed = 0.0f;
            speedActive = false;
            lowSpeedSince = 0;
          }
        } else {
          lowSpeedSince = 0;
        }

        if (speedActive) {
          const float tauMs = (rawSpeed >= filteredSpeed) ? 280.0f : 220.0f;
          float alpha = (float)sampleDt / (tauMs + (float)sampleDt);
          alpha = constrain(alpha, 0.0f, 1.0f);
          filteredSpeed += alpha * (rawSpeed - filteredSpeed);
        }
      }
    } else {
      filteredSpeed = 0.0f;
      speedActive = false;
      lowSpeedSince = 0;
    }
  }

  if (!hasFix || lastSpeedSampleMs == 0 || (now - lastSpeedSampleMs > 1500)) {
    filteredSpeed = 0.0f;
    speedActive = false;
    lowSpeedSince = 0;
  }

  if (speedActive) {
    currentSpeed = constrain((int)roundf(filteredSpeed), 0, 199);
  } else {
    currentSpeed = 0;
  }

  bool isMovingClean = (currentSpeed >= 5) && (hdopVal < 3.0) && (sats >= 4) && hasFix;

  if (isMovingClean && dtMs < 2000) {
    movingMs += dtMs;
  }

  // Max-Speed: kleine Schritte sofort, grosse Spruenge erst nach
  // 3 aufeinanderfolgenden Messungen (GPS-Spike-Schutz).
  if (newSpeedSample) {
    static int pendingMax = 0;
    static int pendingCount = 0;
    if (currentSpeed > maxSpeed && hdopVal < 3.0 && sats >= 4 && hasFix) {
      if (currentSpeed <= maxSpeed + 12) {
        maxSpeed = currentSpeed;
        pendingCount = 0;
      } else {
        if (currentSpeed >= pendingMax - 3) pendingCount++;
        else pendingCount = 1;
        pendingMax = currentSpeed;
        if (pendingCount >= 3) {
          maxSpeed = currentSpeed;
          pendingCount = 0;
        }
      }
    } else {
      pendingCount = 0;
      pendingMax = 0;
    }
  }

  // Streckenmessung mit Ankerpunkt:
  // Der Anker wandert erst, wenn mindestens 4 m gefahren wurden und
  // das Segment zur Geschwindigkeit passt. So sammelt sich die Strecke
  // auch bei 20-40 km/h an, statt pro Fix verworfen zu werden.
  if (hasFix && gps.location.isUpdated()) {
    double lat = gps.location.lat();
    double lon = gps.location.lng();

    if (!isMovingClean) {
      if (currentSpeed == 0) hasAnchor = false;  // im Stand neu verankern, kein Drift-Segment
    } else if (!hasAnchor) {
      anchorLat = lat;
      anchorLon = lon;
      anchorMs = now;
      hasAnchor = true;
    } else {
      double distMeters = TinyGPSPlus::distanceBetween(anchorLat, anchorLon, lat, lon);
      uint32_t segMs = now - anchorMs;
      double expectedMeters = (currentSpeed / 3.6) * (segMs / 1000.0);
      double maxPlausible = 12.0 + expectedMeters * 1.6;

      if (segMs > 10000 || distMeters > maxPlausible + 25.0) {
        // Fix-Luecke oder GPS-Sprung: neu verankern, nichts zaehlen
        anchorLat = lat;
        anchorLon = lon;
        anchorMs = now;
      } else if (distMeters >= 4.0 && distMeters <= maxPlausible) {
        double distKm = distMeters / 1000.0;
        tripKm += distKm;
        odoKm += distKm;
        anchorLat = lat;
        anchorLon = lon;
        anchorMs = now;
      }
      // sonst: Segment noch zu kurz, Anker bleibt stehen und Strecke sammelt sich
    }
  }

  if ((odoKm - lastSavedOdo >= 0.5) ||
      (currentSpeed == 0 && (odoKm - lastSavedOdo >= 0.02))) {
    prefs.putDouble("odo", odoKm);
    lastSavedOdo = odoKm;
  }

#if GPS_DEBUG_LOG
  // Diagnose 1x pro Sekunde: Kommen die Daten frisch an?
  // Erwartung: ca. 400 Zeichen/s, Checksum-Fehler bleibt stehen,
  // Speed-Alter deutlich unter 1000 ms.
  {
    static uint32_t lastLogMs = 0;
    static uint32_t lastChars = 0;
    static uint32_t lastFailed = 0;
    if (now - lastLogMs >= 1000) {
      uint32_t chars = gps.charsProcessed();
      uint32_t failed = gps.failedChecksum();
      Serial.printf("GPS: %lu Zeichen/s, Checksum-Fehler +%lu, Speed-Alter %lu ms, SAT %d, HDOP %.1f, Speed %d km/h\n",
                    (unsigned long)(chars - lastChars),
                    (unsigned long)(failed - lastFailed),
                    (unsigned long)(gps.speed.isValid() ? gps.speed.age() : 9999),
                    sats, hdopVal, currentSpeed);
      lastChars = chars;
      lastFailed = failed;
      lastLogMs = now;
    }
  }
#endif

  saveTripStats(currentSpeed == 0);

  if (millis() - lastDraw >= 100) {  // 10 fps reichen, entlastet die GPS-Verarbeitung
    lastDraw = millis();
    canvas.fillScreen(TFT_BLACK);

    if (currentPage == 0) {
      drawStartPage(currentSpeed, sats, hasFix);
    } else if (currentPage == 1) {
      drawInfoPage(sats, hasFix);
    } else if (currentPage == 2) {
      drawTripStatsPage(currentSpeed, sats, hasFix);
    } else {
      drawOdoEditPage();
    }

    canvas.pushSprite(0, 0);
  }
}
