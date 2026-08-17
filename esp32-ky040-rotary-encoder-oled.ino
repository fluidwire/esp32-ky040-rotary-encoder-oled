/*
 * ESP32 KY-040 Rotary Encoder OLED Menu
 * -------------------------------------
 * Drives a scrollable, selectable menu on an SSD1306 128x64 I2C OLED using a
 * KY-040 rotary encoder. Turn to move the highlight, press to enter an item,
 * turn again to change its value, press to commit, long-press to go back.
 *
 * No WiFi, no broker, no cloud. This is the local-UI building block: the bit
 * you bolt onto a data logger, a bench instrument or a settings panel so the
 * thing can be configured without a laptop attached. Useful for thesis
 * prototypes that have to be demonstrated standalone.
 *
 * The encoder is decoded in an interrupt using a 16-entry quadrature state
 * table rather than the usual "read DT on the falling edge of CLK" trick.
 * That naive method misses steps when you spin fast and double-counts when
 * the contacts bounce; the state table only ever advances on a legal
 * transition, so contact bounce cancels itself out and fast spins still land
 * on the right count. A KY-040 emits four state changes per mechanical
 * detent, so the ISR accumulates quarter-steps and the main loop converts
 * them to detents.
 *
 * Required libraries (install via Library Manager):
 *   - "Adafruit SSD1306" by Adafruit
 *   - "Adafruit GFX Library" by Adafruit (dependency)
 *   - "Adafruit BusIO" by Adafruit (dependency)
 *
 * Wiring:
 *   KY-040 +   -> ESP32 3V3      (the module's pull-ups reference this rail)
 *   KY-040 GND -> ESP32 GND
 *   KY-040 CLK -> ESP32 GPIO32
 *   KY-040 DT  -> ESP32 GPIO33
 *   KY-040 SW  -> ESP32 GPIO25
 *
 *   SSD1306 VCC -> ESP32 3V3
 *   SSD1306 GND -> ESP32 GND
 *   SSD1306 SCL -> ESP32 GPIO22
 *   SSD1306 SDA -> ESP32 GPIO21
 *
 * IoT example by Fluidwire - https://fluidwire.com/
 * MIT licensed. See LICENSE.
 */

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ---------------------------------------------------------------- pins ----
static const int PIN_ENC_CLK = 32;   // quadrature A
static const int PIN_ENC_DT  = 33;   // quadrature B
static const int PIN_ENC_SW  = 25;   // push button, active LOW

static const int PIN_I2C_SDA = 21;
static const int PIN_I2C_SCL = 22;

// -------------------------------------------------------------- display ---
#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64
#define OLED_RESET    -1
#define OLED_ADDR     0x3C

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

// ------------------------------------------------------------- encoder ----
// Indexed by (previous 2-bit state << 2) | current 2-bit state.
// 0 = no movement or an illegal (bounced) transition, +/-1 = one quarter step.
static const int8_t QUAD_TABLE[16] = {
   0, -1,  1,  0,
   1,  0,  0, -1,
  -1,  0,  0,  1,
   0,  1, -1,  0
};

static const int8_t DETENT_QUARTER_STEPS = 4;   // KY-040: 4 transitions/detent

volatile int32_t  encQuarterSteps = 0;
volatile uint8_t  encPrevState    = 0;
volatile uint32_t encEdgeCount    = 0;
volatile uint32_t encBounceCount  = 0;

portMUX_TYPE encMux = portMUX_INITIALIZER_UNLOCKED;

void IRAM_ATTR encoderISR() {
  uint8_t state = (uint8_t)((digitalRead(PIN_ENC_CLK) << 1) | digitalRead(PIN_ENC_DT));

  portENTER_CRITICAL_ISR(&encMux);
  uint8_t index = (uint8_t)(((encPrevState << 2) | state) & 0x0F);
  int8_t  delta = QUAD_TABLE[index];
  if (delta == 0 && state != encPrevState) {
    encBounceCount++;              // illegal transition: contact bounce
  }
  encQuarterSteps += delta;
  encPrevState = state;
  encEdgeCount++;
  portEXIT_CRITICAL_ISR(&encMux);
}

// Returns whole detents turned since the last call, keeping the remainder.
int16_t takeDetents() {
  portENTER_CRITICAL(&encMux);
  int32_t quarters = encQuarterSteps;
  int32_t detents  = quarters / DETENT_QUARTER_STEPS;
  encQuarterSteps  = quarters - (detents * DETENT_QUARTER_STEPS);
  portEXIT_CRITICAL(&encMux);
  return (int16_t)detents;
}

// -------------------------------------------------------------- button ----
static const uint32_t DEBOUNCE_MS   = 25;
static const uint32_t LONG_PRESS_MS = 600;

bool     btnStable      = true;      // true = released (pull-up idle high)
bool     btnLastRead    = true;
uint32_t btnLastChange  = 0;
uint32_t btnPressedAt   = 0;
bool     btnLongFired   = false;

bool eventShortPress = false;
bool eventLongPress  = false;

void pollButton() {
  eventShortPress = false;
  eventLongPress  = false;

  bool raw = (digitalRead(PIN_ENC_SW) == HIGH);
  uint32_t now = millis();

  if (raw != btnLastRead) {
    btnLastRead   = raw;
    btnLastChange = now;
  }

  if ((now - btnLastChange) >= DEBOUNCE_MS && raw != btnStable) {
    btnStable = raw;
    if (!btnStable) {                      // pressed
      btnPressedAt = now;
      btnLongFired = false;
    } else {                               // released
      if (!btnLongFired) eventShortPress = true;
    }
  }

  if (!btnStable && !btnLongFired && (now - btnPressedAt) >= LONG_PRESS_MS) {
    btnLongFired   = true;
    eventLongPress = true;
  }
}

// ---------------------------------------------------------------- menu ----
enum ItemKind { ITEM_VALUE, ITEM_TOGGLE, ITEM_INFO };

struct MenuItem {
  const char *label;
  ItemKind    kind;
  int16_t     value;
  int16_t     vmin;
  int16_t     vmax;
  int16_t     vstep;
  const char *unit;
};

MenuItem menu[] = {
  { "Contrast",  ITEM_VALUE,  200,   0, 255, 15, ""  },
  { "Invert",    ITEM_TOGGLE,   0,   0,   1,  1, ""  },
  { "Interval",  ITEM_VALUE,   10,   1,  60,  1, "s" },
  { "Node ID",   ITEM_VALUE,    1,   1,  99,  1, ""  },
  { "Encoder",   ITEM_INFO,     0,   0,   0,  0, ""  },
  { "About",     ITEM_INFO,     0,   0,   0,  0, ""  }
};
static const uint8_t MENU_LEN = sizeof(menu) / sizeof(menu[0]);

enum UiMode { MODE_LIST, MODE_EDIT, MODE_INFO };

UiMode  uiMode     = MODE_LIST;
uint8_t cursor     = 0;      // highlighted item
uint8_t viewTop    = 0;      // first item drawn
bool    needsRedraw = true;

static const uint8_t ROWS_VISIBLE = 5;
static const uint8_t ROW_HEIGHT   = 9;
static const uint8_t ROW_Y0       = 15;

// --------------------------------------------------------------- render ---
void applyContrast(uint8_t v) {
  display.ssd1306_command(SSD1306_SETCONTRAST);
  display.ssd1306_command(v);
}

void drawHeader(const char *title) {
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.print(title);
  display.drawFastHLine(0, 11, SCREEN_WIDTH, SSD1306_WHITE);
}

// Takes an index rather than a reference: the .ino preprocessor hoists
// function prototypes above the struct definition, so MenuItem must not
// appear in a signature.
void formatValue(uint8_t index, char *out, size_t len) {
  if (menu[index].kind == ITEM_TOGGLE) {
    snprintf(out, len, "%s", menu[index].value ? "ON" : "OFF");
  } else if (menu[index].kind == ITEM_VALUE) {
    snprintf(out, len, "%d%s", menu[index].value, menu[index].unit);
  } else {
    snprintf(out, len, ">");
  }
}

void drawList() {
  display.clearDisplay();
  drawHeader("FLUIDWIRE  SETTINGS");

  for (uint8_t row = 0; row < ROWS_VISIBLE; row++) {
    uint8_t index = viewTop + row;
    if (index >= MENU_LEN) break;

    int16_t y        = ROW_Y0 + (row * ROW_HEIGHT);
    bool    selected = (index == cursor);
    bool    editing  = selected && (uiMode == MODE_EDIT);

    if (selected) {
      display.fillRect(0, y - 1, SCREEN_WIDTH, ROW_HEIGHT, SSD1306_WHITE);
      display.setTextColor(SSD1306_BLACK);
    } else {
      display.setTextColor(SSD1306_WHITE);
    }

    display.setCursor(2, y);
    display.print(menu[index].label);

    char buf[12];
    formatValue(index, buf, sizeof(buf));

    // Right-align the value; 6 px per character at text size 1.
    int16_t x = SCREEN_WIDTH - 2 - (int16_t)(strlen(buf) * 6);
    if (editing) {
      x -= 6;
      display.setCursor(x, y);
      display.print('[');
      display.print(buf);
      display.print(']');
    } else {
      display.setCursor(x, y);
      display.print(buf);
    }
  }

  // Scrollbar - only when the list is taller than the viewport.
  if (MENU_LEN > ROWS_VISIBLE) {
    int16_t trackTop = ROW_Y0 - 1;
    int16_t trackH   = ROWS_VISIBLE * ROW_HEIGHT;
    int16_t thumbH   = (trackH * ROWS_VISIBLE) / MENU_LEN;
    if (thumbH < 4) thumbH = 4;
    int16_t span     = MENU_LEN - ROWS_VISIBLE;
    int16_t thumbY   = trackTop + ((trackH - thumbH) * viewTop) / (span > 0 ? span : 1);
    display.drawFastVLine(SCREEN_WIDTH - 1, trackTop, trackH, SSD1306_WHITE);
    display.fillRect(SCREEN_WIDTH - 2, thumbY, 2, thumbH, SSD1306_WHITE);
  }

  display.display();
}

void drawInfo() {
  display.clearDisplay();
  drawHeader(menu[cursor].label);
  display.setTextColor(SSD1306_WHITE);

  portENTER_CRITICAL(&encMux);
  uint32_t edges   = encEdgeCount;
  uint32_t bounces = encBounceCount;
  portEXIT_CRITICAL(&encMux);

  if (cursor == 4) {                       // Encoder
    display.setCursor(0, ROW_Y0);
    display.print("edges   "); display.print(edges);
    display.setCursor(0, ROW_Y0 + 9);
    display.print("bounces "); display.print(bounces);
    display.setCursor(0, ROW_Y0 + 18);
    display.print("uptime  "); display.print(millis() / 1000); display.print("s");
    display.setCursor(0, ROW_Y0 + 27);
    display.print("4 edges = 1 detent");
  } else {                                 // About
    display.setCursor(0, ROW_Y0);
    display.print("Fluidwire IoT");
    display.setCursor(0, ROW_Y0 + 9);
    display.print("KY-040 + SSD1306");
    display.setCursor(0, ROW_Y0 + 18);
    display.print("fluidwire.com");
  }

  display.setCursor(0, 56);
  display.print("press = back");
  display.display();
}

void redraw() {
  if (uiMode == MODE_INFO) drawInfo();
  else                     drawList();
}

// ---------------------------------------------------------------- input ---
void moveCursor(int16_t detents) {
  int16_t next = (int16_t)cursor + detents;
  if (next < 0)                    next = 0;
  if (next > (int16_t)MENU_LEN - 1) next = MENU_LEN - 1;
  if (next == (int16_t)cursor) return;

  cursor = (uint8_t)next;

  if (cursor < viewTop) {
    viewTop = cursor;
  } else if (cursor >= viewTop + ROWS_VISIBLE) {
    viewTop = cursor - ROWS_VISIBLE + 1;
  }

  Serial.print("[menu] cursor -> ");
  Serial.println(menu[cursor].label);
  needsRedraw = true;
}

void editValue(int16_t detents) {
  MenuItem &item = menu[cursor];
  int32_t next = (int32_t)item.value + ((int32_t)detents * item.vstep);
  if (next < item.vmin) next = item.vmin;
  if (next > item.vmax) next = item.vmax;
  if (next == item.value) return;

  item.value = (int16_t)next;

  if (cursor == 0) applyContrast((uint8_t)item.value);
  if (cursor == 1) display.invertDisplay(item.value != 0);

  char buf[12];
  formatValue(cursor, buf, sizeof(buf));
  Serial.print("[menu] ");
  Serial.print(item.label);
  Serial.print(" = ");
  Serial.println(buf);
  needsRedraw = true;
}

// ----------------------------------------------------------------- boot ---
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("[boot] fluidwire ky-040 oled menu");

  pinMode(PIN_ENC_CLK, INPUT_PULLUP);
  pinMode(PIN_ENC_DT,  INPUT_PULLUP);
  pinMode(PIN_ENC_SW,  INPUT_PULLUP);

  encPrevState = (uint8_t)((digitalRead(PIN_ENC_CLK) << 1) | digitalRead(PIN_ENC_DT));
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_CLK), encoderISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_DT),  encoderISR, CHANGE);

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);

  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println("[oled] NOT FOUND - check wiring and the 0x3C/0x3D address");
    while (true) delay(1000);              // nothing to show without a screen
  }
  Serial.println("[oled] ok");

  applyContrast((uint8_t)menu[0].value);
  display.invertDisplay(menu[1].value != 0);

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 20);
  display.println(" FLUIDWIRE");
  display.setCursor(0, 34);
  display.println(" rotary menu demo");
  display.display();
  delay(1200);

  Serial.println("[menu] turn = move, press = select, hold = back");
  needsRedraw = true;
}

void loop() {
  int16_t detents = takeDetents();
  pollButton();

  if (detents != 0) {
    if (uiMode == MODE_LIST)      moveCursor(detents);
    else if (uiMode == MODE_EDIT) editValue(detents);
    // MODE_INFO ignores rotation
  }

  if (eventShortPress) {
    if (uiMode == MODE_LIST) {
      if (menu[cursor].kind == ITEM_INFO) {
        uiMode = MODE_INFO;
        Serial.print("[menu] open ");
        Serial.println(menu[cursor].label);
      } else if (menu[cursor].kind == ITEM_TOGGLE) {
        editValue(1 - (2 * menu[cursor].value));   // flip 0 <-> 1
      } else {
        uiMode = MODE_EDIT;
        Serial.print("[menu] edit ");
        Serial.println(menu[cursor].label);
      }
    } else if (uiMode == MODE_EDIT) {
      uiMode = MODE_LIST;
      Serial.print("[menu] commit ");
      Serial.println(menu[cursor].label);
    } else {
      uiMode = MODE_LIST;
    }
    needsRedraw = true;
  }

  if (eventLongPress && uiMode != MODE_LIST) {
    uiMode = MODE_LIST;
    Serial.println("[menu] back");
    needsRedraw = true;
  }

  // The Encoder info screen shows live counters, so refresh it periodically.
  static uint32_t lastTick = 0;
  if (uiMode == MODE_INFO && cursor == 4 && (millis() - lastTick) >= 250) {
    lastTick    = millis();
    needsRedraw = true;
  }

  if (needsRedraw) {
    needsRedraw = false;
    redraw();
  }
}
