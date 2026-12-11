// Clawbot — Motion Recorder Edition
// P1: Rotary Encoder | P2: Servo Adapter | P3: ST7735 Display | P4: D-Pad
//
// Controls
//   Knob turn     Move the active joint (2° per click)
//   Knob click    Select the next joint: Shoulder -> Elbow -> Gripper
//   D-pad UP      Erase the recording and start a new one (ON AIR)
//   D-pad DOWN    Save the recording to flash
//   D-pad RIGHT   Play the recording in a loop
//   D-pad CENTER  Stop playback (or stop recording without saving)
//   D-pad LEFT    Erase the recording (RAM and flash)
//
// A recording is a list of frames. Each frame is a pose plus the time it
// takes to reach it from the previous frame. While recording, the pose is
// sampled every SAMPLE_MS. When the arm sits still, no frames are used;
// the pause is logged as one "wait" frame when motion resumes.

#include <RotaryEncoder.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <SPI.h>
#include <Preferences.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSansBold9pt7b.h>

// ── Rotary Encoder (P1) ──
#define BTN_PIN  P1_IO0
#define CLK_PIN  P1_IO1
#define DT_PIN   P1_IO2

// ── Servo Adapter (P2) ──
#define SHOULDER_PIN P2_IO0
#define ELBOW_PIN    P2_IO1
#define GRIPPER_PIN  P2_IO2

// ── ST7735 Display (P3) ──
#define TFT_CS  P3_IO0
#define TFT_RST P3_IO1
#define TFT_DC  P3_IO2

// ── D-Pad (P4) ──
#define DPAD_PIN P4_IO0

// ── D-Pad direction constants (screen-relative, rotation=3) ──
#define DPAD_NONE   0
#define DPAD_SELECT 1
#define DPAD_DOWN   2
#define DPAD_LEFT   3
#define DPAD_RIGHT  4
#define DPAD_UP     5

// ── Servo config ──
#define SERVO_FREQ_HZ  50
#define PWM_BITS       12
#define PWM_MAX        ((1 << PWM_BITS) - 1)
#define SERVO_MIN_US   500
#define SERVO_MAX_US   2500

// ── Recording config ──
#define MAX_FRAMES     1200     // memory slots (6 bytes each, saved to NVS flash)
#define SAMPLE_MS        50     // how often the pose is sampled while recording
#define MAX_WAIT_MS   60000     // longest single wait frame (fits in uint16_t)
#define RETURN_MS       800     // time to move to the first pose at start / each loop

// ── Timing ──
#define DPAD_STABLE_MS     30   // reading must be steady this long to count
#define DRAW_INTERVAL_MS   40
#define HELLO_DRAW_MS    2200
#define HELLO_HOLD_MS     900
#define TRASH_MS         1700
#define DISK_MS          2400
#define STOP_MS          1400
#define MSG_MS           1500
#define HOLD_SHOW_MS      500   // shorter waits keep showing the last motion icon

// ── Motion types shown during playback ──
enum Motion { MOT_HOLD, MOT_LEFT, MOT_RIGHT, MOT_UP, MOT_DOWN, MOT_OPEN, MOT_CLOSE };

// Which icon shows when a joint's angle INCREASES during playback.
// A decrease shows the opposite. If an icon is backwards on your arm,
// swap it here (for example MOT_RIGHT -> MOT_LEFT).
#define SHOULDER_INC_MOTION  MOT_RIGHT
#define ELBOW_INC_MOTION     MOT_UP
#define GRIPPER_INC_MOTION   MOT_OPEN

// ── Colors ──
#define COL_BG      0x0000
#define COL_WHITE   0xFFFF
#define COL_ACTIVE  0xE71C
#define COL_DIM     0x8410
#define COL_DARK    0x2945
#define COL_GREEN   0x07E0
#define COL_YELLOW  0xFFE0
#define COL_RED     0xF800
#define COL_CYAN    0x07FF
#define COL_SILVER  0xC618

RotaryEncoder encoder(CLK_PIN, DT_PIN, RotaryEncoder::LatchMode::TWO03);

SPIClass mySPI(FSPI);
Adafruit_ST7735 tft = Adafruit_ST7735(&mySPI, TFT_CS, TFT_DC, TFT_RST);
GFXcanvas16 canvas(160, 80);
Preferences prefs;

// ── Servo state ──
int  activeServo = 0;
int  angles[3]   = {90, 90, 90};
int  lastPos     = 0;
bool lastBtnState = LOW;
unsigned long lastBtnTime = 0;

const char* servoNames[3] = { "SHOULDER", "ELBOW", "GRIPPER" };
const char* servoShort[3] = { "SHO", "ELB", "GRP" };

// ── Recording ──
struct Frame {
  uint8_t  a[3];   // shoulder, elbow, gripper angles
  uint16_t dt;     // ms to move here from the previous frame
};
Frame frames[MAX_FRAMES];
int   frameCount = 0;
bool  unsaved    = false;      // RAM recording differs from flash

unsigned long recStart       = 0;
unsigned long lastSampleTime = 0;
unsigned long lastEntryTime  = 0;

// ── Mode ──
enum Mode { MODE_IDLE, MODE_REC, MODE_PLAY };
Mode mode = MODE_IDLE;

// ── Playback ──
int   playIdx    = 0;          // frame currently being moved toward
float playFrom[3];
unsigned long segStart = 0;
unsigned long segDur   = 1;
int   loopCount  = 0;
Motion shownMotion = MOT_HOLD;
int    shownJoint  = -1;

// ── Screens ──
enum Screen { SCR_HELLO, SCR_HOME, SCR_TRASH, SCR_DISK, SCR_STOP, SCR_MSG };
Screen screen = SCR_HELLO;
unsigned long screenStart = 0;
unsigned long lastDrawTime = 0;

// Data shown by the save screen and message screen
int  diskMoves  = 0;
int  diskFrames = 0;
bool diskOk     = true;
const char* msgLine1 = "";
const char* msgLine2 = "";

// ── D-Pad ──
int dpadCandidate = DPAD_NONE;
int dpadStable    = DPAD_NONE;
unsigned long dpadCandSince = 0;

// ── Cursive "hello" path (cubic Béziers: start point, then c1, c2, end) ──
const int16_t HELLO_PATH[][2] = {
  {10, 60},
  // h: upstroke and ascender loop
  {22, 58}, {40, 32}, {40, 18},
  {40, 9},  {32, 8},  {31, 20},
  {30, 34}, {28, 50}, {27, 60},
  // h: hump
  {29, 46}, {36, 36}, {42, 42},
  {46, 46}, {44, 58}, {49, 60},
  // connector into e
  {53, 62}, {58, 56}, {60, 52},
  // e
  {66, 50}, {70, 43}, {66, 40},
  {62, 37}, {54, 42}, {55, 50},
  {56, 58}, {62, 62}, {70, 58},
  // first l
  {78, 52}, {86, 26}, {84, 16},
  {83, 8},  {76, 10}, {76, 22},
  {76, 38}, {74, 54}, {78, 59},
  {81, 62}, {87, 58}, {90, 53},
  // second l
  {94, 45}, {100, 24}, {98, 16},
  {97, 8},  {90, 10}, {90, 22},
  {90, 38}, {88, 54}, {92, 59},
  {95, 62}, {101, 58}, {104, 53},
  // o
  {106, 46}, {110, 41}, {114, 41},
  {106, 40}, {102, 49}, {104, 55},
  {107, 61}, {119, 60}, {121, 52},
  {123, 44}, {118, 39}, {114, 41},
  // flourish
  {122, 44}, {134, 44}, {148, 36},
};
#define HELLO_SEGS   ((sizeof(HELLO_PATH) / sizeof(HELLO_PATH[0]) - 1) / 3)
#define HELLO_STEPS  14
#define HELLO_PTS    (HELLO_SEGS * HELLO_STEPS + 1)
float helloX[HELLO_PTS], helloY[HELLO_PTS], helloLen[HELLO_PTS];

// ════════════════════════════════════════════════════════════════
// Helpers
// ════════════════════════════════════════════════════════════════
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static inline int angleToUs(int angle) {
  angle = clampi(angle, 0, 180);
  return (int)(SERVO_MIN_US + (long)(SERVO_MAX_US - SERVO_MIN_US) * angle / 180);
}

static inline int usToDuty(int us) {
  return clampi((int)((long)us * PWM_MAX / 20000), 0, PWM_MAX);
}

static inline void servoWrite(int pin, int angle) {
  // Shoulder (SHOULDER_PIN) and Gripper (GRIPPER_PIN) are mechanically reversed
  int out = (pin == SHOULDER_PIN || pin == GRIPPER_PIN) ? (180 - angle) : angle;
  analogWrite(pin, usToDuty(angleToUs(out)));
}

static inline int servoPin(int idx) {
  return idx == 0 ? SHOULDER_PIN : (idx == 1 ? ELBOW_PIN : GRIPPER_PIN);
}

void writeAllServos() {
  for (int i = 0; i < 3; i++) servoWrite(servoPin(i), angles[i]);
}

void showScreen(Screen s, unsigned long now) {
  screen      = s;
  screenStart = now;
}

void showMessage(const char* l1, const char* l2, unsigned long now) {
  msgLine1 = l1;
  msgLine2 = l2;
  showScreen(SCR_MSG, now);
}

// ════════════════════════════════════════════════════════════════
// D-Pad
// ════════════════════════════════════════════════════════════════
int readDPadRaw() {
  int val = analogRead(DPAD_PIN);
  if (val > 3600)      return DPAD_NONE;
  else if (val > 2750) return DPAD_UP;
  else if (val > 2000) return DPAD_SELECT;
  else if (val > 1150) return DPAD_LEFT;
  else if (val > 350)  return DPAD_RIGHT;
  else                 return DPAD_DOWN;
}

// Returns a direction once per press (after release), otherwise DPAD_NONE.
int pollDPad(unsigned long now) {
  int raw = readDPadRaw();
  if (raw != dpadCandidate) {
    dpadCandidate = raw;
    dpadCandSince = now;
    return DPAD_NONE;
  }
  if (raw != dpadStable && now - dpadCandSince >= DPAD_STABLE_MS) {
    int prev   = dpadStable;
    dpadStable = raw;
    if (raw != DPAD_NONE && prev == DPAD_NONE) return raw;
  }
  return DPAD_NONE;
}

// ════════════════════════════════════════════════════════════════
// Recording storage
// ════════════════════════════════════════════════════════════════
bool addFrame(int a0, int a1, int a2, unsigned long dt) {
  if (frameCount >= MAX_FRAMES) return false;
  Frame &f = frames[frameCount++];
  f.a[0] = (uint8_t)a0;
  f.a[1] = (uint8_t)a1;
  f.a[2] = (uint8_t)a2;
  f.dt   = (uint16_t)(dt > MAX_WAIT_MS ? MAX_WAIT_MS : dt);
  return true;
}

static inline bool frameIsWait(int i) {
  if (i == 0) return false;
  return memcmp(frames[i].a, frames[i - 1].a, 3) == 0;
}

// A "move" is a run of motion frames between waits.
int countMoves() {
  int moves = 0;
  bool inMove = false;
  for (int i = 1; i < frameCount; i++) {
    bool w = frameIsWait(i);
    if (!w && !inMove) moves++;
    inMove = !w;
  }
  return moves;
}

void loadRecording() {
  int n = prefs.getInt("count", 0);
  if (n > 0 && n <= MAX_FRAMES &&
      prefs.getBytesLength("frames") == (size_t)n * sizeof(Frame)) {
    prefs.getBytes("frames", frames, (size_t)n * sizeof(Frame));
    frameCount = n;
  } else {
    frameCount = 0;
  }
  unsaved = false;
  Serial.printf("Loaded %d frames (%d moves) from flash\n", frameCount, countMoves());
}

bool writeRecording() {
  if (frameCount == 0) {
    prefs.remove("frames");
    prefs.putInt("count", 0);
    return true;
  }
  size_t bytes   = (size_t)frameCount * sizeof(Frame);
  size_t written = prefs.putBytes("frames", frames, bytes);
  bool ok = (written == bytes) && prefs.putInt("count", frameCount) > 0;
  return ok;
}

// ════════════════════════════════════════════════════════════════
// Record / save / erase
// ════════════════════════════════════════════════════════════════
void startRecording(unsigned long now) {
  mode       = MODE_REC;
  frameCount = 0;
  unsaved    = true;
  addFrame(angles[0], angles[1], angles[2], 0);   // starting pose
  recStart = lastSampleTime = lastEntryTime = now;
  showScreen(SCR_HOME, now);
  Serial.println("Recording started");
}

// Log the pause between the last frame and now (used when recording ends).
void finishRecording(unsigned long now) {
  unsigned long gap = now - lastEntryTime;
  if (gap > 2UL * SAMPLE_MS && frameCount < MAX_FRAMES) {
    const Frame &last = frames[frameCount - 1];
    addFrame(last.a[0], last.a[1], last.a[2], gap);
  }
  mode = MODE_IDLE;
}

void saveRecording(unsigned long now) {
  if (mode == MODE_REC) finishRecording(now);
  if (frameCount == 0) {
    showMessage("NOTHING", "TO SAVE", now);
    return;
  }
  diskOk     = writeRecording();
  diskFrames = frameCount;
  diskMoves  = countMoves();
  if (diskOk) unsaved = false;
  showScreen(SCR_DISK, now);
  Serial.printf("Saved %d frames (%d moves): %s\n", diskFrames, diskMoves, diskOk ? "OK" : "FAILED");
}

void updateRecording(unsigned long now) {
  if (now - lastSampleTime < SAMPLE_MS) return;
  lastSampleTime = now;

  const Frame &last = frames[frameCount - 1];
  bool moved = last.a[0] != angles[0] || last.a[1] != angles[1] || last.a[2] != angles[2];
  unsigned long gap = now - lastEntryTime;

  if (!moved) {
    // Very long pause: split it so each wait fits in one frame
    if (gap >= MAX_WAIT_MS) {
      addFrame(last.a[0], last.a[1], last.a[2], gap);
      lastEntryTime = now;
    }
  } else {
    if (gap > 2UL * SAMPLE_MS) {
      // The arm was still: log the wait, then the move over one sample
      unsigned long wait = gap - SAMPLE_MS;
      addFrame(last.a[0], last.a[1], last.a[2], wait);
      lastEntryTime += wait;
      gap = SAMPLE_MS;
    }
    if (frameCount < MAX_FRAMES) {
      addFrame(angles[0], angles[1], angles[2], gap);
      lastEntryTime = now;
    }
  }

  if (frameCount >= MAX_FRAMES) {
    Serial.println("Memory full: saving");
    saveRecording(now);
  }
}

void eraseRecording(unsigned long now) {
  mode       = MODE_IDLE;
  frameCount = 0;
  unsaved    = false;
  prefs.remove("frames");
  prefs.putInt("count", 0);
  showScreen(SCR_TRASH, now);
  Serial.println("Recording erased");
}

// ════════════════════════════════════════════════════════════════
// Playback
// ════════════════════════════════════════════════════════════════
static inline Motion opposite(Motion m) {
  if (m == MOT_HOLD) return m;
  return (Motion)((m % 2 == 1) ? m + 1 : m - 1);
}

// Pick the icon for the segment that just started.
void classifySegment() {
  const uint8_t *to = frames[playIdx].a;
  int best = -1, bestMag = 0;
  for (int j = 0; j < 3; j++) {
    int d = abs((int)to[j] - (int)lroundf(playFrom[j]));
    if (d > bestMag) { bestMag = d; best = j; }
  }
  if (best < 0) {
    if (segDur < HOLD_SHOW_MS) return;   // brief pause: keep the last icon
    shownMotion = MOT_HOLD;
    shownJoint  = -1;
    return;
  }
  const Motion inc[3] = { SHOULDER_INC_MOTION, ELBOW_INC_MOTION, GRIPPER_INC_MOTION };
  bool up = to[best] > lroundf(playFrom[best]);
  shownMotion = up ? inc[best] : opposite(inc[best]);
  shownJoint  = best;
}

void startPlayback(unsigned long now) {
  if (frameCount == 0) {
    showMessage("NOTHING", "RECORDED", now);
    return;
  }
  mode      = MODE_PLAY;
  playIdx   = 0;
  loopCount = 1;
  for (int j = 0; j < 3; j++) playFrom[j] = (float)angles[j];
  segStart  = now;
  segDur    = RETURN_MS;
  shownMotion = MOT_HOLD;
  shownJoint  = -1;
  classifySegment();
  showScreen(SCR_HOME, now);
  Serial.printf("Playback started: %d frames\n", frameCount);
}

void updatePlayback(unsigned long now) {
  // Advance through every segment that has finished (keeps timing exact)
  while (now - segStart >= segDur) {
    segStart += segDur;
    for (int j = 0; j < 3; j++) playFrom[j] = frames[playIdx].a[j];
    playIdx++;
    if (playIdx >= frameCount) {
      playIdx = 0;
      loopCount++;
      segDur = RETURN_MS;
    } else {
      segDur = frames[playIdx].dt ? frames[playIdx].dt : 1;
    }
    classifySegment();
  }

  float t = (float)(now - segStart) / (float)segDur;
  for (int j = 0; j < 3; j++) {
    float target = frames[playIdx].a[j];
    angles[j] = (int)lroundf(playFrom[j] + (target - playFrom[j]) * t);
  }
  writeAllServos();
}

// ════════════════════════════════════════════════════════════════
// D-Pad actions
// ════════════════════════════════════════════════════════════════
void handleDPad(int dir, unsigned long now) {
  if (dir == DPAD_NONE || screen == SCR_HELLO) return;

  switch (dir) {
    case DPAD_LEFT:
      eraseRecording(now);
      break;

    case DPAD_UP:
      if (mode != MODE_REC) startRecording(now);
      break;

    case DPAD_DOWN:
      saveRecording(now);
      break;

    case DPAD_RIGHT:
      if (mode == MODE_IDLE) startPlayback(now);
      break;

    case DPAD_SELECT:
      if (mode == MODE_PLAY) {
        mode = MODE_IDLE;
        showScreen(SCR_STOP, now);
        Serial.println("Playback stopped");
      } else if (mode == MODE_REC) {
        finishRecording(now);
        showScreen(SCR_STOP, now);
        Serial.println("Recording stopped (not saved)");
      }
      break;
  }
}

// ════════════════════════════════════════════════════════════════
// Drawing helpers
// ════════════════════════════════════════════════════════════════
// Draws text centered on cx. For GFX fonts y is the baseline; for the
// built-in font (font == NULL) y is the top of the text.
void textCentered(const char* s, int cx, int y, const GFXfont* font, uint8_t size, uint16_t col) {
  canvas.setFont(font);
  canvas.setTextSize(size);
  canvas.setTextColor(col);
  int16_t x1, y1;
  uint16_t w, h;
  canvas.getTextBounds(s, 0, y, &x1, &y1, &w, &h);
  canvas.setCursor(cx - (int)w / 2 - x1, y);
  canvas.print(s);
}

void textAt(const char* s, int x, int y, const GFXfont* font, uint8_t size, uint16_t col) {
  canvas.setFont(font);
  canvas.setTextSize(size);
  canvas.setTextColor(col);
  canvas.setCursor(x, y);
  canvas.print(s);
}

// Filled line with rounded ends, r = half the thickness.
void thickLine(float x0, float y0, float x1, float y1, int r, uint16_t c) {
  float dx = x1 - x0, dy = y1 - y0;
  float len = sqrtf(dx * dx + dy * dy);
  if (len > 0.5f) {
    float nx = -dy / len * r, ny = dx / len * r;
    canvas.fillTriangle(lroundf(x0 + nx), lroundf(y0 + ny), lroundf(x1 + nx), lroundf(y1 + ny),
                        lroundf(x1 - nx), lroundf(y1 - ny), c);
    canvas.fillTriangle(lroundf(x0 + nx), lroundf(y0 + ny), lroundf(x1 - nx), lroundf(y1 - ny),
                        lroundf(x0 - nx), lroundf(y0 - ny), c);
  }
  canvas.fillCircle(lroundf(x0), lroundf(y0), r, c);
  canvas.fillCircle(lroundf(x1), lroundf(y1), r, c);
}

uint16_t lerpColor(uint8_t r0, uint8_t g0, uint8_t b0, uint8_t r1, uint8_t g1, uint8_t b1, float t) {
  return tft.color565(r0 + (r1 - r0) * t, g0 + (g1 - g0) * t, b0 + (b1 - b0) * t);
}

void drawServoBar(int barX, int barY, int barW, int angle, bool active) {
  uint16_t lineCol = active ? COL_WHITE  : 0x39E7;
  uint16_t tickCol = active ? COL_ACTIVE : 0x4A49;
  int midY = barY + 4;
  canvas.drawFastHLine(barX, midY, barW, lineCol);
  canvas.drawFastVLine(barX, midY - 2, 5, lineCol);
  canvas.drawFastVLine(barX + barW - 1, midY - 2, 5, lineCol);
  canvas.drawFastVLine(barX + barW / 2, midY - 1, 3, active ? COL_GREEN : 0x2965);
  int tickX = barX + (int)((long)angle * (barW - 1) / 180);
  canvas.fillRect(tickX - 1, midY - 4, 3, 9, tickCol);
}

// Three rows: label, position bar, angle. Active joint highlighted.
void drawJointRows(int y0) {
  char buf[8];
  for (int i = 0; i < 3; i++) {
    bool active = (i == activeServo);
    int y = y0 + i * 12;
    uint16_t col = active ? COL_ACTIVE : 0x39E7;
    if (active) canvas.fillRect(0, y - 2, 160, 12, 0x1082);
    textAt(servoShort[i], 4, y, NULL, 1, col);
    drawServoBar(26, y - 1, 104, angles[i], active);
    snprintf(buf, sizeof(buf), "%3d", angles[i]);
    textAt(buf, 136, y, NULL, 1, col);
  }
}

// ════════════════════════════════════════════════════════════════
// Screens
// ════════════════════════════════════════════════════════════════
void buildHelloPath() {
  int n = 0;
  float total = 0;
  helloX[0] = HELLO_PATH[0][0];
  helloY[0] = HELLO_PATH[0][1];
  helloLen[0] = 0;
  for (unsigned s = 0; s < HELLO_SEGS; s++) {
    const int16_t *p0 = HELLO_PATH[s * 3];
    const int16_t *c1 = HELLO_PATH[s * 3 + 1];
    const int16_t *c2 = HELLO_PATH[s * 3 + 2];
    const int16_t *p1 = HELLO_PATH[s * 3 + 3];
    for (int k = 1; k <= HELLO_STEPS; k++) {
      float t = (float)k / HELLO_STEPS, u = 1 - t;
      float x = u*u*u*p0[0] + 3*u*u*t*c1[0] + 3*u*t*t*c2[0] + t*t*t*p1[0];
      float y = u*u*u*p0[1] + 3*u*u*t*c1[1] + 3*u*t*t*c2[1] + t*t*t*p1[1];
      n++;
      total += sqrtf((x - helloX[n-1]) * (x - helloX[n-1]) + (y - helloY[n-1]) * (y - helloY[n-1]));
      helloX[n] = x;
      helloY[n] = y;
      helloLen[n] = total;
    }
  }
}

void drawHello(unsigned long el) {
  canvas.fillScreen(COL_BG);
  float total = helloLen[HELLO_PTS - 1];
  float t = el >= HELLO_DRAW_MS ? 1.0f : (float)el / HELLO_DRAW_MS;
  t = 1 - (1 - t) * (1 - t);                       // ease out
  float upTo = total * t;
  int i;
  for (i = 1; i < (int)HELLO_PTS && helloLen[i] <= upTo; i++) {
    uint16_t c = lerpColor(0, 200, 255, 255, 80, 200, helloLen[i] / total);
    thickLine(helloX[i-1], helloY[i-1], helloX[i], helloY[i], 1, c);
  }
  if (i < (int)HELLO_PTS) {
    // partial last segment + pen tip
    float segLen = helloLen[i] - helloLen[i-1];
    float f = segLen > 0 ? (upTo - helloLen[i-1]) / segLen : 0;
    float x = helloX[i-1] + (helloX[i] - helloX[i-1]) * f;
    float y = helloY[i-1] + (helloY[i] - helloY[i-1]) * f;
    thickLine(helloX[i-1], helloY[i-1], x, y, 1, lerpColor(0, 200, 255, 255, 80, 200, upTo / total));
    canvas.fillCircle(lroundf(x), lroundf(y), 2, COL_WHITE);
  }
}

void drawReady(unsigned long now) {
  canvas.fillScreen(COL_BG);
  textCentered("Clawbot", 80, 20, &FreeSansBold12pt7b, 1, COL_WHITE);

  // Breathing green dot + READY
  float b = 0.5f + 0.5f * sinf(now * 0.004f);
  canvas.fillCircle(7, 30, 3, tft.color565(0, 90 + 165 * b, 0));
  textAt("READY", 14, 27, NULL, 1, COL_GREEN);

  char buf[24];
  int moves = countMoves();
  if (frameCount == 0) {
    textAt("NO RECORDING", 156 - 12 * 6, 27, NULL, 1, COL_DIM);
  } else {
    snprintf(buf, sizeof(buf), "%d MOVE%s%s", moves, moves == 1 ? "" : "S", unsaved ? "*" : "");
    textAt(buf, 156 - strlen(buf) * 6, 27, NULL, 1, unsaved ? COL_YELLOW : COL_CYAN);
  }
  canvas.drawFastHLine(0, 38, 160, COL_DARK);
  drawJointRows(44);
}

void drawRecording(unsigned long now) {
  canvas.fillScreen(COL_BG);
  bool on = ((now - recStart) / 400) % 2 == 0;

  // Flashing red light and border
  if (on) {
    canvas.drawRect(0, 0, 160, 80, COL_RED);
    canvas.drawRect(1, 1, 158, 78, COL_RED);
    canvas.fillCircle(15, 14, 8, COL_RED);
    canvas.fillCircle(13, 12, 2, 0xFB2C);          // highlight
  } else {
    canvas.fillCircle(15, 14, 8, 0x3000);
    canvas.drawCircle(15, 14, 8, 0x6000);
  }
  textAt("ON AIR", 28, 22, &FreeSansBold12pt7b, 1, on ? COL_RED : 0x9000);

  // Elapsed time
  char buf[16];
  unsigned long s = (now - recStart) / 1000;
  snprintf(buf, sizeof(buf), "%lu:%02lu", s / 60, s % 60);
  textAt(buf, 154 - strlen(buf) * 6, 6, NULL, 1, COL_WHITE);

  // Memory used
  textAt("MEM", 4, 29, NULL, 1, COL_DIM);
  int w = (int)(100L * frameCount / MAX_FRAMES);
  canvas.drawRect(26, 29, 102, 7, COL_DARK);
  canvas.fillRect(27, 30, w, 5, frameCount > MAX_FRAMES * 9 / 10 ? COL_RED : COL_YELLOW);
  snprintf(buf, sizeof(buf), "%d%%", (int)(100L * frameCount / MAX_FRAMES));
  textAt(buf, 132, 29, NULL, 1, COL_DIM);

  drawJointRows(44);
}

// Arrow pointing in a direction, centered on (cx, cy), shifted by off along it.
void drawArrow(int cx, int cy, Motion m, float off, uint16_t col) {
  // Arrow pointing right in local coords
  const float pts[7][2] = { {-16, -4}, {4, -4}, {4, -12}, {18, 0}, {4, 12}, {4, 4}, {-16, 4} };
  float X[7], Y[7];
  for (int i = 0; i < 7; i++) {
    float x = pts[i][0] + off, y = pts[i][1];
    switch (m) {
      case MOT_LEFT:  X[i] = -x; Y[i] = y;  break;
      case MOT_UP:    X[i] = y;  Y[i] = -x; break;
      case MOT_DOWN:  X[i] = y;  Y[i] = x;  break;
      default:        X[i] = x;  Y[i] = y;  break;
    }
    X[i] += cx;
    Y[i] += cy;
  }
  // Shaft (two triangles) and head
  canvas.fillTriangle(X[0], Y[0], X[1], Y[1], X[5], Y[5], col);
  canvas.fillTriangle(X[0], Y[0], X[5], Y[5], X[6], Y[6], col);
  canvas.fillTriangle(X[2], Y[2], X[3], Y[3], X[4], Y[4], col);
}

// Claw seen from the front; open = 0 (closed) .. 1 (wide open).
void drawClaw(int cx, int cy, float open, uint16_t col) {
  canvas.fillRoundRect(cx - 12, cy - 28, 24, 10, 3, COL_SILVER);
  canvas.fillRect(cx - 4, cy - 34, 8, 6, COL_DIM);
  for (int side = -1; side <= 1; side += 2) {
    float px = cx + side * 6, py = cy - 18;
    float a1 = (6 + open * 34) * 0.01745f;            // upper finger, out from vertical
    float x1 = px + side * sinf(a1) * 20, y1 = py + cosf(a1) * 20;
    float a2 = a1 - 55 * 0.01745f;                    // tip hooks inward
    float x2 = x1 + side * sinf(a2) * 13, y2 = y1 + cosf(a2) * 13;
    thickLine(px, py, x1, y1, 2, col);
    thickLine(x1, y1, x2, y2, 2, col);
    canvas.fillCircle(lroundf(px), lroundf(py), 3, COL_DIM);
  }
}

void drawHourglass(int cx, int cy, float t, uint16_t col) {
  canvas.drawFastHLine(cx - 13, cy - 22, 27, col);
  canvas.drawFastHLine(cx - 13, cy + 22, 27, col);
  canvas.drawLine(cx - 11, cy - 21, cx, cy, col);
  canvas.drawLine(cx + 11, cy - 21, cx, cy, col);
  canvas.drawLine(cx - 11, cy + 21, cx, cy, col);
  canvas.drawLine(cx + 11, cy + 21, cx, cy, col);
  // Sand: top shrinks, bottom grows
  int top = (int)(18 * (1 - t)), bot = (int)(18 * t);
  if (top > 1) canvas.fillTriangle(cx - top / 2, cy - top - 1, cx + top / 2, cy - top - 1, cx, cy - 1, COL_YELLOW);
  if (bot > 1) canvas.fillTriangle(cx - bot / 2, cy + 20, cx + bot / 2, cy + 20, cx, cy + 20 - bot, COL_YELLOW);
  if (t < 0.95f) canvas.drawFastVLine(cx, cy, 20 - bot, COL_YELLOW);
}

void drawPlaying(unsigned long now) {
  canvas.fillScreen(COL_BG);

  // Icon panel
  const int cx = 36, cy = 40;
  float ph = (now % 900) / 900.0f;
  switch (shownMotion) {
    case MOT_LEFT: case MOT_RIGHT: case MOT_UP: case MOT_DOWN: {
      float off = -5 + 10 * ph;
      drawArrow(cx, cy, shownMotion, off - 12, 0x3186);   // trail
      drawArrow(cx, cy, shownMotion, off, COL_YELLOW);
      break;
    }
    case MOT_OPEN:
      drawClaw(cx, cy + 6, ph < 0.75f ? ph / 0.75f : 1.0f, COL_YELLOW);
      break;
    case MOT_CLOSE:
      drawClaw(cx, cy + 6, ph < 0.75f ? 1 - ph / 0.75f : 0.0f, COL_YELLOW);
      break;
    default:
      drawHourglass(cx, cy, (now % 1500) / 1500.0f, COL_SILVER);
      break;
  }
  canvas.drawFastVLine(72, 4, 72, COL_DARK);

  // Text panel
  const int x0 = 78;
  canvas.fillTriangle(x0, 4, x0, 12, x0 + 6, 8, COL_GREEN);
  textAt("PLAYING", x0 + 10, 5, NULL, 1, COL_GREEN);

  const char* word;
  switch (shownMotion) {
    case MOT_LEFT:  word = "LEFT";  break;
    case MOT_RIGHT: word = "RIGHT"; break;
    case MOT_UP:    word = "UP";    break;
    case MOT_DOWN:  word = "DOWN";  break;
    case MOT_OPEN:  word = "OPEN";  break;
    case MOT_CLOSE: word = "CLOSE"; break;
    default:        word = "WAIT";  break;
  }
  textAt(shownJoint >= 0 ? servoNames[shownJoint] : "HOLDING", x0, 20, NULL, 1, COL_DIM);
  textAt(word, x0, 45, &FreeSansBold9pt7b, 1, COL_YELLOW);

  char buf[16];
  snprintf(buf, sizeof(buf), "LOOP %d", loopCount);
  textAt(buf, x0, 54, NULL, 1, COL_CYAN);

  // Progress through the recording
  int w = 76;
  canvas.drawRect(x0, 67, w, 6, COL_DARK);
  canvas.fillRect(x0 + 1, 68, (int)((long)(w - 2) * playIdx / frameCount), 4, COL_GREEN);
}

void drawTrash(unsigned long el) {
  canvas.fillScreen(COL_BG);
  float t = (float)el / TRASH_MS;
  const int cx = 40;

  // Lid angle: opens, paper drops in, closes
  float lid;
  if (t < 0.2f)       lid = t / 0.2f;
  else if (t < 0.55f) lid = 1;
  else if (t < 0.7f)  lid = 1 - (t - 0.55f) / 0.15f;
  else                lid = 0;

  // Crumpled paper falling into the can
  if (t > 0.18f && t < 0.6f) {
    float p = (t - 0.18f) / 0.37f;
    int py = -6 + (int)(56 * p * p);
    canvas.fillCircle(cx - 2, py, 6, COL_WHITE);
    canvas.drawLine(cx - 6, py - 2, cx + 1, py + 3, COL_DIM);
    canvas.drawLine(cx - 3, py - 5, cx - 1, py + 4, COL_DIM);
  }

  // Can body (tapered) with ridges
  uint16_t body = COL_SILVER;
  canvas.fillTriangle(cx - 15, 32, cx + 15, 32, cx - 12, 74, body);
  canvas.fillTriangle(cx + 15, 32, cx + 12, 74, cx - 12, 74, body);
  for (int i = -1; i <= 1; i++) canvas.drawLine(cx + i * 7, 37, cx + i * 6, 69, COL_DIM);

  // Lid hinged on the right; a small shake after it closes
  float shake = (t > 0.7f && t < 0.85f) ? sinf(t * 120) * 1.5f : 0;
  float hx = cx + 17 + shake, hy = 29;
  float a = lid * 75 * 0.01745f;
  float lx = hx - cosf(a) * 34, ly = hy - sinf(a) * 34;
  thickLine(lx, ly, hx, hy, 2, COL_WHITE);
  // Handle: short bar above the middle of the lid
  float dx = cosf(a), dy = sinf(a);              // along the lid
  float hcx = (lx + hx) / 2 + dy * 4, hcy = (ly + hy) / 2 - dx * 4;
  thickLine(hcx - dx * 4, hcy - dy * 4, hcx + dx * 4, hcy + dy * 4, 1, COL_WHITE);

  textCentered("RECORDING", 114, 24, NULL, 1, COL_DIM);
  if (t > 0.55f) textCentered("DELETED", 114, 50, &FreeSansBold9pt7b, 1, COL_RED);
}

void drawDisk(unsigned long el) {
  canvas.fillScreen(COL_BG);
  const int cx = 34, cy = 40, r = 27;

  // Spinning disc: fast, slowing down near the end
  float spin = el < 1600 ? el * 0.018f : 1600 * 0.018f + (el - 1600) * 0.006f;
  canvas.fillCircle(cx, cy, r, COL_SILVER);
  const uint16_t sheen[2] = { 0x867F, 0xFDF7 };     // blue and pink reflections
  for (int k = 0; k < 2; k++) {
    float a = spin + k * 3.1416f;
    for (int s = 0; s < 3; s++) {
      float a0 = a + s * 0.15f, a1 = a0 + 0.15f;
      canvas.fillTriangle(cx, cy, cx + cosf(a0) * (r - 1), cy + sinf(a0) * (r - 1),
                          cx + cosf(a1) * (r - 1), cy + sinf(a1) * (r - 1), sheen[k]);
    }
  }
  canvas.drawCircle(cx, cy, r, COL_WHITE);
  canvas.fillCircle(cx, cy, 9, 0x8410);
  canvas.drawCircle(cx, cy, 9, COL_WHITE);
  canvas.fillCircle(cx, cy, 3, COL_BG);

  char buf[24];
  const int x0 = 70, mid = 115;
  if (el < 900) {
    int dots = (el / 200) % 4;
    snprintf(buf, sizeof(buf), "SAVING%.*s", dots, "...");
    textAt(buf, x0, 34, NULL, 1, COL_WHITE);
  } else if (!diskOk) {
    textCentered("SAVE", mid, 30, &FreeSansBold9pt7b, 1, COL_RED);
    textCentered("FAILED", mid, 50, &FreeSansBold9pt7b, 1, COL_RED);
  } else {
    textCentered("SAVED!", mid, 18, &FreeSansBold9pt7b, 1, COL_GREEN);
    snprintf(buf, sizeof(buf), "%d", diskMoves);
    textCentered(buf, mid, 44, &FreeSansBold12pt7b, 1, COL_WHITE);
    textCentered(diskMoves == 1 ? "MOVE" : "MOVES", mid, 50, NULL, 1, COL_CYAN);
    snprintf(buf, sizeof(buf), "%d/%d slots", diskFrames, MAX_FRAMES);
    textCentered(buf, mid, 66, NULL, 1, COL_DIM);
  }
}

void drawStop(unsigned long el) {
  canvas.fillScreen(COL_BG);
  float t = el < 150 ? el / 150.0f : 1.0f;
  float s = t < 1 ? t * 1.1f : 1.0f;               // small pop-in
  const int cx = 80, cy = 40;
  float R = 38 * s;
  for (int layer = 0; layer < 2; layer++) {
    float rr = layer == 0 ? R : R - 3;
    uint16_t c = layer == 0 ? COL_WHITE : COL_RED;
    for (int k = 0; k < 8; k++) {
      float a0 = (22.5f + 45 * k) * 0.01745f, a1 = a0 + 45 * 0.01745f;
      canvas.fillTriangle(cx, cy, cx + cosf(a0) * rr, cy + sinf(a0) * rr,
                          cx + cosf(a1) * rr, cy + sinf(a1) * rr, c);
    }
  }
  if (t >= 1) textCentered("STOP", cx, cy + 7, &FreeSansBold9pt7b, 1, COL_WHITE);
}

void drawMessage() {
  canvas.fillScreen(COL_BG);
  canvas.drawRoundRect(4, 4, 152, 72, 6, COL_YELLOW);
  textCentered(msgLine1, 80, 36, &FreeSansBold9pt7b, 1, COL_YELLOW);
  textCentered(msgLine2, 80, 58, &FreeSansBold9pt7b, 1, COL_YELLOW);
}

void drawCurrentScreen(unsigned long now) {
  unsigned long el = now - screenStart;

  // Timed screens fall back to the home screen when done
  unsigned long dur = 0;
  switch (screen) {
    case SCR_HELLO: dur = HELLO_DRAW_MS + HELLO_HOLD_MS; break;
    case SCR_TRASH: dur = TRASH_MS; break;
    case SCR_DISK:  dur = DISK_MS;  break;
    case SCR_STOP:  dur = STOP_MS;  break;
    case SCR_MSG:   dur = MSG_MS;   break;
    default: break;
  }
  if (dur && el >= dur) {
    showScreen(SCR_HOME, now);
    el = 0;
  }

  switch (screen) {
    case SCR_HELLO: drawHello(el);  break;
    case SCR_TRASH: drawTrash(el);  break;
    case SCR_DISK:  drawDisk(el);   break;
    case SCR_STOP:  drawStop(el);   break;
    case SCR_MSG:   drawMessage();  break;
    default:
      if (mode == MODE_REC)       drawRecording(now);
      else if (mode == MODE_PLAY) drawPlaying(now);
      else                        drawReady(now);
      break;
  }
  tft.drawRGBBitmap(0, 0, canvas.getBuffer(), 160, 80);
}

// ════════════════════════════════════════════════════════════════
// Setup / loop
// ════════════════════════════════════════════════════════════════
void setup() {
  Serial.begin(115200);
  Serial.println("Clawbot (motion recorder) starting...");

  pinMode(BTN_PIN, INPUT);

  int servoPins[3] = { SHOULDER_PIN, ELBOW_PIN, GRIPPER_PIN };
  for (int i = 0; i < 3; i++) {
    pinMode(servoPins[i], OUTPUT);
    analogWriteFrequency(servoPins[i], SERVO_FREQ_HZ);
    analogWriteResolution(servoPins[i], PWM_BITS);
    servoWrite(servoPins[i], 90);
  }

  mySPI.begin(SCK, MISO, MOSI);
  tft.initR(INITR_MINI160x80);
  tft.setRotation(3);
  tft.fillScreen(0x0000);
  canvas.setTextWrap(false);

  prefs.begin("clawbot", false);
  loadRecording();
  buildHelloPath();
  showScreen(SCR_HELLO, millis());

  Serial.println("Knob: move joint | Knob click: next joint");
  Serial.println("D-pad  UP: record | DOWN: save | RIGHT: play | CENTER: stop | LEFT: erase");
}

void loop() {
  encoder.tick();
  unsigned long now = millis();

  // ── Encoder rotation (disabled during playback) ──
  if (mode != MODE_PLAY) {
    int newPos = encoder.getPosition();
    if (newPos != lastPos) {
      int delta = newPos - lastPos;
      angles[activeServo] = clampi(angles[activeServo] + delta * 2, 0, 180);
      servoWrite(servoPin(activeServo), angles[activeServo]);
      lastPos = newPos;
    }
  } else {
    lastPos = encoder.getPosition();
  }

  // ── Encoder button: cycle active servo ──
  bool btn = digitalRead(BTN_PIN);
  if (btn == HIGH && lastBtnState == LOW && (now - lastBtnTime > 150)) {
    activeServo = (activeServo + 1) % 3;
    Serial.printf("Active servo: %s\n", servoNames[activeServo]);
    lastBtnTime = now;
  }
  lastBtnState = btn;

  // ── D-pad ──
  handleDPad(pollDPad(now), now);

  // ── Record / play ──
  if (mode == MODE_REC)  updateRecording(now);
  if (mode == MODE_PLAY) updatePlayback(now);

  // ── Display ──
  if (now - lastDrawTime >= (unsigned long)DRAW_INTERVAL_MS) {
    drawCurrentScreen(now);
    lastDrawTime = now;
  }
}
