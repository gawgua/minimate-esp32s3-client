#include <Arduino.h>
#include <esp_system.h>
#include <stdarg.h>
#include <algorithm>
#include <atomic>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <ESP_I2S.h>
#include <SPI.h>
#include <WebSocketsClient.h>
#include <WiFi.h>

#include "config.h"
#include "face_render.h"

// Three tasks share the work, so a slow step in one never stalls the others:
//   audio (core 1, priority 5): the only user of the mic and speaker I2S.
//   net   (core 0, priority 3): next to the Wi-Fi stack, the only user of the WebSocket.
//   ui    (Arduino loop, core 1, priority 1): state machine, button, serial, TFT.
// They talk through queues and atomics. Mic audio passes through a ring buffer, so a Wi-Fi
// stall delays sending instead of overflowing the 90 ms of mic DMA.

namespace {
constexpr uint32_t SAMPLE_RATE = 16000;
constexpr size_t CHUNK_SAMPLES = 800;  // 50 ms, 1600 bytes of PCM16.
constexpr size_t CHUNK_BYTES = CHUNK_SAMPLES * 2;
constexpr size_t MIN_SAMPLES = SAMPLE_RATE * 4 / 10;
constexpr size_t RECORDING_SAMPLES = SAMPLE_RATE * 5;
constexpr uint32_t REPLY_TIMEOUT_MS = 120000;
// Spoken replies are buffered whole, then played. The server caps them at 15 s
// (REPLY_MAX_SECONDS in app/protocol.py). Without PSRAM the buffer holds 3 s.
constexpr size_t REPLY_MAX_BYTES = SAMPLE_RATE * 2 * 15;
constexpr size_t REPLY_FALLBACK_BYTES = SAMPLE_RATE * 2 * 3;
// Mic audio waiting to be sent. With PSRAM it holds a whole recording; without, 1 s.
constexpr size_t MIC_BUFFER_BYTES = RECORDING_SAMPLES * 2;
constexpr size_t MIC_FALLBACK_BYTES = SAMPLE_RATE * 2;
constexpr size_t PLAYBACK_CHUNK_BYTES = 1600;

// ST7789 2.0" 240x320 TFT on hardware SPI (the S3's FSPI pins), used in landscape.
constexpr int TFT_SCLK = 12;
constexpr int TFT_MOSI = 11;
constexpr int TFT_CS = 10;
constexpr int TFT_DC = 9;
constexpr int TFT_RST = 8;
constexpr uint32_t TFT_SPI_HZ = 40000000;
constexpr int SCREEN_WIDTH = 320;
constexpr int SCREEN_HEIGHT = 240;
constexpr uint16_t FACE_COLOR = 0x9F3F;  // RGB565 for #9EE7FF.
constexpr uint16_t BACKGROUND = 0x0000;
// The progress bar sits in the blank rows under the face, 1 px in from the edges.
constexpr int BAR_TOP = face::H + 1;
constexpr int BAR_HEIGHT = SCREEN_HEIGHT - face::H - 2;
constexpr uint32_t BLEND_MS = 300;     // One face turns into the next over this long.
constexpr uint32_t BLEND_FRAME_MS = 40;
constexpr uint32_t SPIN_FRAME_MS = 120;  // PROCESSING's petals keep turning.
constexpr uint32_t ANIM_FRAME_MS = 66;   // Blink, bob, talk and listen: face area only.
constexpr uint32_t BLINK_MS = 160;
constexpr float BOB_PX = 1.5f;
constexpr uint32_t BOB_PERIOD_MS = 3000;
// A push button from BUTTON_PIN to GND.
constexpr int BUTTON_PIN = 14;
constexpr uint32_t DEBOUNCE_MS = 30;
// How long a reply or error face stays before the idle face returns.
constexpr uint32_t RESULT_FACE_MS = 3000;
constexpr uint32_t UI_PERIOD_MS = 5;

// Focus timer. The server sends the commands; this board owns the countdown.
constexpr uint32_t FOCUS_MAX_SECONDS = 3600;  // MAX_FOCUS_SECONDS in app/focus.py.
constexpr uint32_t FOCUS_CANCEL_HOLD_MS = 5000;  // Holding the button this long cancels it.
constexpr uint32_t FOCUS_DONE_MS = 8000;         // How long 00:00:00 stays after the alarm starts.
constexpr int ALARM_BEEPS = 4;
constexpr int ALARM_HZ = 880;
constexpr int ALARM_ON_MS = 220;
constexpr int ALARM_OFF_MS = 180;
// The countdown ring: a circle outline that unwinds clockwise from 12 o'clock.
constexpr int RING_CX = SCREEN_WIDTH / 2;
constexpr int RING_CY = SCREEN_HEIGHT / 2;
constexpr int RING_OUTER = 116;
constexpr int RING_INNER = 104;
constexpr int RING_SEGMENTS = 360;
constexpr uint16_t RING_COLOR = 0x1656;   // Teal #14C8B4.
constexpr uint16_t TRACK_COLOR = 0x09C7;  // Dark teal #0B3A38, the part already elapsed.
constexpr uint16_t HOURS_COLOR = 0xFFE0;    // Yellow.
constexpr uint16_t MINUTES_COLOR = 0x3EF0;  // Green #3DDC84.
constexpr uint16_t SECONDS_COLOR = 0x4D1F;  // Blue #4DA3FF.
constexpr uint16_t COLON_COLOR = 0xBDF7;
// HH:MM:SS in the 5x7 font at size 4 is 8 cells of 24 px, centred in the ring.
constexpr int DIGITS_SIZE = 4;
constexpr int DIGITS_X = (SCREEN_WIDTH - 8 * 6 * DIGITS_SIZE) / 2;
constexpr int DIGITS_Y = RING_CY - 4 * DIGITS_SIZE;

constexpr BaseType_t NET_CORE = 0;  // Where Arduino runs the Wi-Fi stack.
constexpr BaseType_t AUDIO_CORE = 1;
constexpr UBaseType_t NET_PRIORITY = 3;
constexpr UBaseType_t AUDIO_PRIORITY = 5;  // Above the Arduino loop's 1.
// Stack sizes in bytes. Wi-Fi start, the WebSocket connect and log formatting all run on net.
constexpr uint32_t NET_STACK = 16384;
constexpr uint32_t AUDIO_STACK = 8192;

enum class State { Idle, Recording, Waiting, Speaking };

// Indexes into EXPR in minimate_expr_v6.h, in the same order.
enum class Face : uint8_t {
  Idle,
  Listening,
  Processing,
  Speaking,
  Error,
  Greeting,
  Success,
  FocusStart,
  FocusCancel,
  CheckFocus,
  ReminderSet,
  ReminderList,
  Repeat,
  Answer,
  Clarification,  // UNCLEAR
  Unsupported,
  Count,
};
static_assert(sizeof(EXPR) / sizeof(EXPR[0]) == static_cast<size_t>(Face::Count),
              "Face must list every expression in minimate_expr_v6.h");
// Names the server may send as `FACE <name>`, indexed by Face.
const char *const FACE_NAMES[] = {
    "idle",         "listening",   "processing",    "speaking", "error",  "greeting",
    "success",      "focus_start", "focus_cancel",  "check_focus", "reminder_set",
    "reminder_list", "repeat",     "answer",        "unclear",  "unsupported",
};
static_assert(sizeof(FACE_NAMES) / sizeof(FACE_NAMES[0]) == static_cast<size_t>(Face::Count),
              "Name every face");

// IDs from the Minimate classifier's config.json id2label mapping.
enum class IntentId : int8_t {
  None = -1,
  CheckFocusSession = 0,
  FocusSessionControl = 1,
  Greeting = 2,
  OpenQuestion = 3,
  OutOfScope = 4,
  RepeatResponse = 5,
  ScheduleReminder = 6,
};
constexpr int32_t UNEXPECTED_REPLY = 100;

// Indexed by IntentId.
const char *const INTENT_NAMES[] = {
    "check_focus_session", "focus_session_control", "greeting",          "open_question",
    "out_of_scope",        "repeat_response",       "schedule_reminder",
};

// Face shown after each reply, indexed by IntentId. -1 uses Face::Clarification. A server that
// knows more (a saved versus a listed reminder, say) sends `FACE <name>` first.
constexpr Face INTENT_FACES[] = {
    Face::CheckFocus,   // check_focus_session
    Face::Speaking,     // focus_session_control
    Face::Greeting,     // greeting
    Face::Answer,       // open_question
    Face::Unsupported,  // out_of_scope
    Face::Repeat,       // repeat_response
    Face::ReminderSet,  // schedule_reminder
};
static_assert(sizeof(INTENT_FACES) / sizeof(INTENT_FACES[0]) ==
                  static_cast<int>(IntentId::ScheduleReminder) + 1,
              "Give every intent a face");

// ---- Messages between tasks ----
enum class Event : uint8_t {
  Connected,
  Disconnected,
  MicStarted,
  MicFailed,     // value: MicError
  MicDone,       // value: 1 if finished (END queued), 0 if aborted; bytes: audio dropped
  SendFailed,
  Reply,         // value: intent ID, -1, or UNEXPECTED_REPLY; bytes, dropped: reply audio
  PlaybackDone,  // value: 1 if the speaker failed
  Focus,         // value: FocusAction; bytes: seconds for Start
  Remind,        // value: reminder ID; bytes, dropped: reminder audio
  FaceHint,      // value: Face for the reply that follows
  BeepDone,      // value: 1 if the speaker failed
};
struct UiEvent {
  Event type;
  int32_t value;
  uint32_t bytes;
  uint32_t dropped;
};
enum MicError : int32_t { MicBeginFailed, MicWarmUpFailed, MicReadFailed };
const char *const MIC_ERRORS[] = {
    "Could not start I2S. Check microphone pins.",
    "I2S warm-up failed. Check microphone wiring.",
    "I2S read failed. Dropping recording.",
};
enum class AudioJob : uint8_t { Record, Play, Beep };
struct AudioCommand {
  AudioJob job;
  uint32_t bytes;
};
enum class NetCommand : uint8_t { End, Disconnect, RemindOk, RemindBusy };
enum class MicStop : uint8_t { None, Finish, Abort };
enum class FocusAction : int32_t { Start, Pause, Resume, Stop };
enum class FocusKind : uint8_t { Idle, Running, Paused, Done };
// What the board reports to the server before END, indexed by the report code below.
const char *const FOCUS_REPORT_NAMES[] = {"idle", "running", "paused"};

QueueHandle_t uiEvents;
QueueHandle_t audioCommands;
QueueHandle_t netCommands;
TaskHandle_t netHandle = nullptr;
TaskHandle_t audioHandle = nullptr;

// ---- Shared state ----
std::atomic<bool> connected{false};
std::atomic<size_t> micSamples{0};
std::atomic<MicStop> micStop{MicStop::None};
std::atomic<bool> playbackStop{false};
// The UI task publishes the timer for the net task: 0 idle, 1 running, 2 paused.
std::atomic<uint8_t> focusReportKind{0};
std::atomic<uint32_t> focusReportSeconds{0};
// The UI task says when a pushed reminder may use the reply buffer and the speaker.
std::atomic<bool> uiIdle{false};
// For the face: the voice level of the last mic chunk, and how far a reply has played.
std::atomic<uint16_t> micLevel{0};
std::atomic<bool> replyPlaying{false};
std::atomic<uint32_t> playedBytes{0};
std::atomic<uint32_t> playTotal{0};
// Ring buffer from the audio task to the net task. The counters only grow; a byte's
// position is its counter modulo micCapacity.
uint8_t *micAudio = nullptr;
size_t micCapacity = 0;
std::atomic<size_t> micWritten{0};
std::atomic<size_t> micSent{0};
// Written by the net task while it accepts a reply, then read by the audio task after the
// Reply event hands it over. Never both at once.
uint8_t *replyAudio = nullptr;
size_t replyCapacity = 0;

// ---- Audio task only ----
I2SClass microphone;
I2SClass speaker;
// INMP441 sends 24-bit samples at the start of a 32-bit I2S slot.
uint32_t slots[CHUNK_SAMPLES];
uint8_t pcm[CHUNK_BYTES];

// ---- Net task only ----
WebSocketsClient socket;
bool acceptingReply = false;
bool acceptingRemind = false;  // Between the server's `REMIND <id>` and `REMIND END`.
long remindId = 0;
size_t replyBytes = 0;
size_t replyDropped = 0;

// ---- UI task only ----
State state = State::Idle;
uint32_t waitingSince = 0;
Adafruit_ST7789 tft(&SPI, TFT_CS, TFT_DC, TFT_RST);
bool displayDirty = true;
// What the panel shows, so each frame only sends the rows and columns that changed.
// The face is drawn here (PSRAM, face::W x face::H) and sent to the panel in one go.
uint16_t *faceFrame = nullptr;
// Reply or error face shown for RESULT_FACE_MS while idle.
Face resultFace = Face::Idle;
uint32_t resultSince = 0;
// Face on screen, and the one it is blending from. Face::Count until the first frame is drawn.
Face shownFace = Face::Count;
Face fromFace = Face::Idle;
uint32_t faceSince = 0;
uint32_t drawnAt = 0;
bool blending = false;
// Set by the server's `FACE <name>` before a reply; used instead of INTENT_FACES.
Face hintFace = Face::Count;
uint32_t animAt = 0;
// The strip under the face takes the face's pastel; the bar its stroke colour.
uint16_t stripColor = BACKGROUND;
uint16_t barColor = FACE_COLOR;
uint32_t blinkAt = 0;
uint32_t nextBlinkAt = 3000;
float talkLevel = 0;
int shownBar = 0;
// Focus timer state. endsAt is a millis() time while running; leftMs holds the time while paused.
FocusKind focusKind = FocusKind::Idle;
uint32_t focusTotalMs = 0;
uint32_t focusEndsAt = 0;
uint32_t focusLeftMs = 0;
uint32_t focusDoneAt = 0;
bool alarmPending = false;  // The timer ended but the speaker is busy.
bool alarmRinging = false;
// What the panel shows for the countdown, so each pass only redraws what changed.
bool focusOnScreen = false;
bool focusViewDirty = false;
int ringElapsed = -1;
bool ringLit = true;
int shownHours = -1;
int shownMinutes = -1;
int shownSeconds = -1;
bool digitsVisible = true;

// ---- Logging, from any task ----
// Log lines go to Serial and to the server's /dashboard, so logs stay visible on external
// power without USB. Lines wait here while the server is unreachable; the oldest drop first.
constexpr size_t LOG_QUEUE_LINES = 24;
constexpr size_t LOG_LINE_CHARS = 160;
SemaphoreHandle_t logLock;
char logQueue[LOG_QUEUE_LINES][LOG_LINE_CHARS];
size_t logHead = 0;
size_t logCount = 0;
size_t logsDropped = 0;
uint32_t logHeadSeq = 0;  // Counts head moves, so the net task never pops a line it didn't send.

void deviceLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
void deviceLog(const char *format, ...) {
  char line[LOG_LINE_CHARS];
  const uint32_t now = millis();
  // Uptime stamps keep queued lines in order even when they reach the server late.
  const int prefix = snprintf(line, sizeof(line), "LOG [%lu.%03lus] ",
                              static_cast<unsigned long>(now / 1000),
                              static_cast<unsigned long>(now % 1000));
  va_list args;
  va_start(args, format);
  vsnprintf(line + prefix, sizeof(line) - prefix, format, args);
  va_end(args);
  xSemaphoreTake(logLock, portMAX_DELAY);
  Serial.println(line + 4);  // Serial shows the line without the LOG prefix.
  if (logCount == LOG_QUEUE_LINES) {
    logHead = (logHead + 1) % LOG_QUEUE_LINES;
    --logCount;
    ++logsDropped;
    ++logHeadSeq;
  }
  memcpy(logQueue[(logHead + logCount) % LOG_QUEUE_LINES], line, sizeof(line));
  ++logCount;
  xSemaphoreGive(logLock);
}

void postUi(Event type, int32_t value = 0, uint32_t bytes = 0, uint32_t dropped = 0) {
  const UiEvent event{type, value, bytes, dropped};
  // The UI drains its queue every 5 ms, so this only waits if it is badly stuck.
  if (xQueueSend(uiEvents, &event, pdMS_TO_TICKS(1000)) != pdTRUE) {
    Serial.println("UI event queue full");
  }
}

void sendNet(NetCommand command) { xQueueSend(netCommands, &command, pdMS_TO_TICKS(1000)); }

const char *resetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_BROWNOUT: return "brownout, check the 5 V supply";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_EXT: return "reset pin";
    default: return "other";
  }
}

// ======================= Audio task (core 1) =======================

bool writeMic(const uint8_t *data, size_t size) {
  const size_t written = micWritten.load(std::memory_order_relaxed);
  if (written + size - micSent.load(std::memory_order_acquire) > micCapacity) return false;
  const size_t offset = written % micCapacity;
  const size_t first = std::min(size, micCapacity - offset);
  memcpy(micAudio + offset, data, first);
  memcpy(micAudio, data + first, size - first);
  micWritten.store(written + size, std::memory_order_release);
  return true;
}

void record() {
  microphone.setPins(MIC_SCK, MIC_WS, -1, MIC_SD);
  const auto micSlot = MIC_SLOT == 0 ? I2S_STD_SLOT_LEFT : I2S_STD_SLOT_RIGHT;
  if (!microphone.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT,
                        I2S_SLOT_MODE_MONO, micSlot)) {
    postUi(Event::MicFailed, MicBeginFailed);
    return;
  }
  // Discard 300 ms so the microphone can settle after its clock starts.
  for (int chunk = 0; chunk < 6; ++chunk) {
    if (microphone.readBytes(reinterpret_cast<char *>(slots), sizeof(slots)) != sizeof(slots)) {
      microphone.end();
      postUi(Event::MicFailed, MicWarmUpFailed);
      return;
    }
  }
  postUi(Event::MicStarted);
  size_t samples = 0;
  uint32_t dropped = 0;
  bool finished = false;
  for (;;) {
    const size_t bytesRead = microphone.readBytes(reinterpret_cast<char *>(slots), sizeof(slots));
    if (!bytesRead || bytesRead % sizeof(slots[0]) != 0) {
      microphone.end();
      postUi(Event::MicFailed, MicReadFailed);
      return;
    }
    const size_t count = std::min(bytesRead / sizeof(slots[0]), RECORDING_SAMPLES - samples);
    for (size_t i = 0; i < count; ++i) {
      // Keep the top 16 bits of the selected slot and write them little-endian.
      pcm[2 * i] = static_cast<uint8_t>(slots[i] >> 16);
      pcm[2 * i + 1] = static_cast<uint8_t>(slots[i] >> 24);
    }
    // Half the peak-to-peak range: the INMP441's large DC offset doesn't count as voice.
    int16_t lo = INT16_MAX, hi = INT16_MIN;
    for (size_t i = 0; i < count; ++i) {
      const int16_t v = static_cast<int16_t>(pcm[2 * i] | (pcm[2 * i + 1] << 8));
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
    if (count) micLevel.store(static_cast<uint16_t>((int32_t(hi) - lo) / 2));
    if (!writeMic(pcm, count * 2)) dropped += count * 2;  // Only when Wi-Fi falls 1 s behind.
    samples += count;
    micSamples.store(samples);
    const MicStop stop = micStop.load();
    if (samples == RECORDING_SAMPLES || stop == MicStop::Finish) {
      finished = true;
      break;
    }
    if (stop == MicStop::Abort) break;
  }
  microphone.end();
  // Queued after the last write, so the net task sends every byte before END.
  if (finished) sendNet(NetCommand::End);
  postUi(Event::MicDone, finished, dropped);
}

void play(size_t bytes) {
  static const uint8_t silence[PLAYBACK_CHUNK_BYTES] = {};
  auto *samples = reinterpret_cast<int16_t *>(replyAudio);
  if (SPEAKER_VOLUME < 100) {
    for (size_t i = 0; i < bytes / 2; ++i) {
      samples[i] = static_cast<int16_t>(int32_t(samples[i]) * int32_t(SPEAKER_VOLUME) / 100);
    }
  }
  bool failed = false;
  speaker.setPins(SPEAKER_BCLK, SPEAKER_LRC, SPEAKER_DIN);
  // Mono with both slots set sends each sample on left and right, which suits the
  // MAX98357A's default (L+R)/2 mode.
  if (speaker.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO,
                    I2S_STD_SLOT_BOTH)) {
    playTotal.store(bytes);
    playedBytes.store(0);
    replyPlaying.store(true);
    for (size_t offset = 0; offset < bytes && !playbackStop.load();) {
      const size_t written =
          speaker.write(replyAudio + offset, std::min(PLAYBACK_CHUNK_BYTES, bytes - offset));
      if (!written) {
        failed = true;
        break;
      }
      offset += written;
      playedBytes.store(offset);
    }
    replyPlaying.store(false);
    // Push silence through the 90 ms of DMA buffers so the last word plays before the clock
    // stops. Without a clock the amplifier shuts down, so it stays quiet between replies.
    for (int i = 0; i < 4; ++i) speaker.write(silence, sizeof(silence));
    speaker.end();
  } else {
    failed = true;
  }
  postUi(Event::PlaybackDone, failed);
}

// The focus timer's alarm: a few beeps, built on the fly so the reply buffer stays free.
void beep() {
  static const uint8_t silence[PLAYBACK_CHUNK_BYTES] = {};
  static int16_t block[SAMPLE_RATE / 100];  // 10 ms.
  const int32_t amplitude = 20000 * int32_t(SPEAKER_VOLUME) / 100;
  bool failed = false;
  speaker.setPins(SPEAKER_BCLK, SPEAKER_LRC, SPEAKER_DIN);
  if (speaker.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO,
                    I2S_STD_SLOT_BOTH)) {
    float phase = 0;
    for (int count = 0; count < ALARM_BEEPS && !failed && !playbackStop.load(); ++count) {
      for (int ms = 0; ms < ALARM_ON_MS + ALARM_OFF_MS && !playbackStop.load(); ms += 10) {
        const bool on = ms < ALARM_ON_MS;
        for (size_t i = 0; i < SAMPLE_RATE / 100; ++i) {
          block[i] = on ? static_cast<int16_t>(amplitude * sinf(phase)) : 0;
          phase += 2 * PI * ALARM_HZ / SAMPLE_RATE;
          if (phase > 2 * PI) phase -= 2 * PI;
        }
        if (!speaker.write(reinterpret_cast<uint8_t *>(block), sizeof(block))) {
          failed = true;
          break;
        }
      }
    }
    for (int i = 0; i < 4; ++i) speaker.write(silence, sizeof(silence));
    speaker.end();
  } else {
    failed = true;
  }
  postUi(Event::BeepDone, failed);
}

void audioTask(void *) {
  AudioCommand command;
  for (;;) {
    if (xQueueReceive(audioCommands, &command, portMAX_DELAY) != pdTRUE) continue;
    if (command.job == AudioJob::Record) {
      record();
    } else if (command.job == AudioJob::Beep) {
      beep();
    } else {
      play(command.bytes);
    }
  }
}

// ======================= Net task (core 0) =======================

void discardMicAudio() {
  micSent.store(micWritten.load(std::memory_order_acquire), std::memory_order_release);
}

void dropConnection() {
  acceptingReply = false;
  discardMicAudio();
  socket.disconnect();  // Runs socketEvent(WStype_DISCONNECTED) before returning.
}

// Sends every mic byte written so far. Returns false if the connection failed.
bool sendMicAudio() {
  for (;;) {
    const size_t sent = micSent.load(std::memory_order_relaxed);
    const size_t available = micWritten.load(std::memory_order_acquire) - sent;
    if (!available) return true;
    if (!connected.load()) {
      discardMicAudio();  // The recording is already aborted.
      return false;
    }
    const size_t offset = sent % micCapacity;
    const size_t size = std::min({available, CHUNK_BYTES, micCapacity - offset});
    if (!socket.sendBIN(micAudio + offset, size)) {
      deviceLog("Could not send audio. Dropping recording.");
      dropConnection();
      postUi(Event::SendFailed);
      return false;
    }
    micSent.store(sent + size, std::memory_order_release);
  }
}

// Tells the server whether a pushed reminder was taken, so it can retry a busy one.
void sendRemindAck(const char *word, long id) {
  char line[32];
  snprintf(line, sizeof(line), "REMIND %s %ld", word, id);
  if (connected.load()) socket.sendTXT(line);
}

void sendEnd() {
  if (!sendMicAudio()) return;  // Everything recorded goes out before END.
  if (acceptingRemind) {
    // A recording started while a reminder was arriving. The reply needs the buffer.
    acceptingRemind = false;
    sendRemindAck("BUSY", remindId);
  }
  replyBytes = 0;
  replyDropped = 0;
  acceptingReply = true;
  // The server answers check_focus_session from this. Old servers ignore it.
  char focus[32];
  snprintf(focus, sizeof(focus), "FOCUS %s %lu", FOCUS_REPORT_NAMES[focusReportKind.load()],
           static_cast<unsigned long>(focusReportSeconds.load()));
  if (!connected.load() || !socket.sendTXT(focus) || !socket.sendTXT("END")) {
    deviceLog("Could not send END.");
    dropConnection();
    postUi(Event::SendFailed);
  }
}

void flushLogs() {
  char line[LOG_LINE_CHARS];
  while (connected.load()) {
    xSemaphoreTake(logLock, portMAX_DELAY);
    const size_t dropped = logsDropped;
    const size_t count = logCount;
    const uint32_t seq = logHeadSeq;
    if (count) memcpy(line, logQueue[logHead], sizeof(line));
    xSemaphoreGive(logLock);
    if (dropped) {
      snprintf(line, sizeof(line), "LOG %u older lines dropped while offline",
               static_cast<unsigned>(dropped));
      if (!socket.sendTXT(line)) return;
      xSemaphoreTake(logLock, portMAX_DELAY);
      logsDropped -= dropped;
      xSemaphoreGive(logLock);
      continue;
    }
    if (!count || !socket.sendTXT(line)) return;  // Keep the line and retry next loop.
    xSemaphoreTake(logLock, portMAX_DELAY);
    if (logHeadSeq == seq) {
      logHead = (logHead + 1) % LOG_QUEUE_LINES;
      --logCount;
      ++logHeadSeq;
    }
    xSemaphoreGive(logLock);
  }
}

void socketEvent(WStype_t type, uint8_t *payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      connected = true;
      socket.sendTXT("CAP focus");   // Tells the server it may send focus commands.
      socket.sendTXT("CAP remind");  // And that it may push due reminders.
      socket.sendTXT("CAP face");    // And name the face for each reply.
      deviceLog("ASR connected. Press the button or enter r to record, s to stop.");
      postUi(Event::Connected);
      break;
    case WStype_DISCONNECTED:
      acceptingReply = false;
      acceptingRemind = false;
      discardMicAudio();
      if (connected.exchange(false)) {
        deviceLog("ASR disconnected. Any current recording was dropped.");
        postUi(Event::Disconnected);
      }
      break;
    case WStype_BIN:
      if (acceptingReply || acceptingRemind) {
        const size_t kept = std::min(length, replyCapacity - replyBytes);
        if (kept) memcpy(replyAudio + replyBytes, payload, kept);
        replyBytes += kept;
        replyDropped += length - kept;
      }
      break;
    case WStype_TEXT: {
      if (length >= 7 && !memcmp(payload, "REMIND ", 7)) {
        // A due reminder: `REMIND <id>`, its audio, then `REMIND END`. Only taken while idle.
        char text[32] = {};
        memcpy(text, payload, std::min(length, sizeof(text) - 1));
        long id = 0;
        if (!strcmp(text, "REMIND END")) {
          if (acceptingRemind) {
            acceptingRemind = false;
            postUi(Event::Remind, static_cast<int32_t>(remindId), replyBytes, replyDropped);
          }
        } else if (sscanf(text, "REMIND %ld", &id) == 1) {
          if (acceptingReply || acceptingRemind || !uiIdle.load()) {
            sendRemindAck("BUSY", id);
          } else {
            acceptingRemind = true;
            remindId = id;
            replyBytes = 0;
            replyDropped = 0;
          }
        } else {
          deviceLog("Ignored reminder frame: %s", text);
        }
        break;
      }
      if (length >= 5 && !memcmp(payload, "FACE ", 5)) {
        // The face for the reply that follows. Not the end of the reply.
        char name[24] = {};
        memcpy(name, payload + 5, std::min(length - 5, sizeof(name) - 1));
        for (int i = 0; i < static_cast<int>(Face::Count); ++i) {
          if (!strcmp(name, FACE_NAMES[i])) postUi(Event::FaceHint, i);
        }
        break;
      }
      if (length >= 6 && !memcmp(payload, "FOCUS ", 6)) {
        // A focus command arrives before the reply audio and is not the end of the reply.
        char text[32] = {};
        memcpy(text, payload, std::min(length, sizeof(text) - 1));
        unsigned long seconds = 0;
        if (sscanf(text, "FOCUS start %lu", &seconds) == 1) {
          postUi(Event::Focus, static_cast<int32_t>(FocusAction::Start), seconds);
        } else if (!strcmp(text, "FOCUS pause")) {
          postUi(Event::Focus, static_cast<int32_t>(FocusAction::Pause));
        } else if (!strcmp(text, "FOCUS resume")) {
          postUi(Event::Focus, static_cast<int32_t>(FocusAction::Resume));
        } else if (!strcmp(text, "FOCUS stop")) {
          postUi(Event::Focus, static_cast<int32_t>(FocusAction::Stop));
        } else {
          deviceLog("Ignored focus frame: %s", text);
        }
        break;
      }
      int32_t intent = UNEXPECTED_REPLY;
      if (length == 1 && payload[0] >= '0' &&
          payload[0] <= '0' + static_cast<int>(IntentId::ScheduleReminder)) {
        intent = payload[0] - '0';
      } else if (length == 2 && payload[0] == '-' && payload[1] == '1') {
        intent = static_cast<int32_t>(IntentId::None);
      }
      const bool wasAccepting = acceptingReply;
      acceptingReply = false;  // The text frame ends the reply. Hand the buffer over.
      postUi(Event::Reply, intent, wasAccepting ? replyBytes : 0,
             wasAccepting ? replyDropped : 0);
      break;
    }
    default:
      break;
  }
}

void netTask(void *) {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  socket.begin(ASR_HOST, ASR_PORT, "/ws/asr", "");
  socket.onEvent(socketEvent);
  socket.setReconnectInterval(2000);
  socket.enableHeartbeat(15000, 3000, 2);
  bool wifiWasUp = false;
  for (;;) {
    const bool wifiUp = WiFi.status() == WL_CONNECTED;
    if (wifiUp != wifiWasUp) {
      wifiWasUp = wifiUp;
      if (wifiUp) {
        deviceLog("Wi-Fi connected, IP %s, RSSI %d dBm", WiFi.localIP().toString().c_str(),
                  WiFi.RSSI());
      } else {
        deviceLog("Wi-Fi lost");
      }
    }
    if (!wifiUp) {
      if (connected.load()) dropConnection();
      discardMicAudio();
      NetCommand command;
      while (xQueueReceive(netCommands, &command, 0) == pdTRUE) {
        if (command == NetCommand::End) postUi(Event::SendFailed);
      }
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    socket.loop();
    sendMicAudio();
    NetCommand command;
    while (xQueueReceive(netCommands, &command, 0) == pdTRUE) {
      if (command == NetCommand::End) {
        sendEnd();
      } else if (command == NetCommand::RemindOk) {
        sendRemindAck("OK", remindId);
      } else if (command == NetCommand::RemindBusy) {
        sendRemindAck("BUSY", remindId);
      } else {
        dropConnection();
      }
    }
    flushLogs();
    vTaskDelay(1);  // Lets core 0's idle task run, which the task watchdog checks.
  }
}

// ======================= UI task (Arduino loop, core 1) =======================

void showResult(Face face) {
  resultFace = face;
  resultSince = millis();
}

Face currentFace(uint32_t now) {
  if (state == State::Recording) return Face::Listening;
  if (state == State::Waiting) return Face::Processing;
  if (state == State::Speaking) return resultFace;
  if (resultFace != Face::Idle && now - resultSince < RESULT_FACE_MS) return resultFace;
  return Face::Idle;
}

// Small motion on top of the expression: blink, bob, the mouth with the reply, the eyes with
// the voice.
face::Anim currentAnim(uint32_t now) {
  face::Anim anim;
  anim.bob = BOB_PX * sinf(now * (2 * PI / BOB_PERIOD_MS));
  if (now >= nextBlinkAt) {
    blinkAt = now;
    nextBlinkAt = now + 2500 + esp_random() % 3000;
  }
  const uint32_t since = now - blinkAt;
  if (since < BLINK_MS) anim.blink = 1 - fabsf(2.0f * since / BLINK_MS - 1);
  if (state == State::Recording) anim.pupil = 1 + 0.35f * fminf(1, micLevel.load() / 6000.0f);
  if (state == State::Speaking && replyPlaying.load()) {
    // Loudness of the 20 ms the speaker is playing now (samples are already volume-scaled).
    const size_t at = std::min<size_t>(playedBytes.load() / 2, playTotal.load() / 2);
    const size_t end = std::min<size_t>(at + SAMPLE_RATE / 50, playTotal.load() / 2);
    const auto *samples = reinterpret_cast<const int16_t *>(replyAudio);
    float sum = 0;
    for (size_t i = at; i < end; ++i) sum += float(samples[i]) * samples[i];
    const float rms = end > at ? sqrtf(sum / (end - at)) : 0;
    talkLevel = 0.5f * talkLevel + 0.5f * fminf(1, rms / 4000);
    anim.talk = talkLevel;
  } else {
    talkLevel = 0;
  }
  return anim;
}

// Draws the face, blending from fromFace, and sends the clip area to the panel. A full frame
// redraws the body; an animation frame only the face area.
void drawFace(Face face, uint32_t now, bool full) {
  if (!faceFrame) return;
  const float t = blending ? fminf(1, float(now - faceSince) / BLEND_MS) : 1;
  const float spin = face == Face::Processing ? now * 0.0008f : 0;
  const Expr &to = EXPR[static_cast<int>(face)];
  const face::Rect clip = full ? face::FULL : face::faceRect(to);
  face::render(faceFrame, EXPR[static_cast<int>(fromFace)], to, t, spin, currentAnim(now), clip);
  // SPI reads from internal RAM, a few rows at a time: SPI reading PSRAM directly crashed the board
  // (cache fault, interrupt watchdog reset) while Wi-Fi wrote to flash.
  static uint16_t band[face::W * 8];
  const int width = clip.x1 - clip.x0;
  tft.startWrite();
  tft.setAddrWindow(clip.x0, clip.y0, width, clip.y1 - clip.y0);
  for (int y = clip.y0; y < clip.y1; y += 8) {
    const int rows = std::min(8, clip.y1 - y);
    for (int r = 0; r < rows; ++r) {
      memcpy(band + r * width, faceFrame + (y + r) * face::W + clip.x0, width * sizeof(uint16_t));
    }
    tft.writePixels(band, rows * width);
  }
  tft.endWrite();
  if (full) {
    const Expr shown = face::blend(EXPR[static_cast<int>(fromFace)], to, t);
    const uint16_t strip = face::background(shown);
    barColor = face::strokeColor(shown);
    if (strip != stripColor) {
      stripColor = strip;
      tft.fillRect(0, face::H, SCREEN_WIDTH, SCREEN_HEIGHT - face::H, strip);
      shownBar = 0;  // Redrawn over the new strip by the caller.
    }
  }
  if (t >= 1) blending = false;
  static bool timedFull = false, timedPart = false;
  bool &timed = full ? timedFull : timedPart;
  if (!timed) {
    timed = true;
    deviceLog("Face %s drawn in %lu ms", full ? "frame" : "area",
              static_cast<unsigned long>(millis() - now));
  }
  if (full) drawnAt = now;
  animAt = now;
}

void drawBar(int width) {
  if (width < shownBar) {
    tft.fillRect(0, BAR_TOP, SCREEN_WIDTH, BAR_HEIGHT, stripColor);
    shownBar = 0;
  }
  if (width > shownBar) {
    tft.fillRect(shownBar, BAR_TOP, width - shownBar, BAR_HEIGHT, barColor);
    shownBar = width;
  }
}

// ---- Focus countdown view ----

uint32_t focusRemainingMs(uint32_t now) {
  if (focusKind == FocusKind::Running) {
    const int32_t left = static_cast<int32_t>(focusEndsAt - now);
    return left > 0 ? left : 0;
  }
  return focusKind == FocusKind::Paused ? focusLeftMs : 0;
}

// One 1-degree slice of the ring, a little wider than its step so neighbours leave no gap.
void drawRingSegment(int index, uint16_t color) {
  const float step = 2 * PI / RING_SEGMENTS;
  const float a0 = (index - 0.3f) * step;
  const float a1 = (index + 1.3f) * step;
  // Angles run clockwise from 12 o'clock.
  const int xo0 = RING_CX + lroundf(RING_OUTER * sinf(a0));
  const int yo0 = RING_CY - lroundf(RING_OUTER * cosf(a0));
  const int xo1 = RING_CX + lroundf(RING_OUTER * sinf(a1));
  const int yo1 = RING_CY - lroundf(RING_OUTER * cosf(a1));
  const int xi0 = RING_CX + lroundf(RING_INNER * sinf(a0));
  const int yi0 = RING_CY - lroundf(RING_INNER * cosf(a0));
  const int xi1 = RING_CX + lroundf(RING_INNER * sinf(a1));
  const int yi1 = RING_CY - lroundf(RING_INNER * cosf(a1));
  tft.fillTriangle(xo0, yo0, xo1, yo1, xi0, yi0, color);
  tft.fillTriangle(xo1, yo1, xi1, yi1, xi0, yi0, color);
}

// Redraws the whole ring: the first `elapsed` slices as track, the rest teal if lit.
void drawRing(int elapsed, bool lit) {
  for (int i = 0; i < RING_SEGMENTS; ++i) {
    drawRingSegment(i, (lit && i >= elapsed) ? RING_COLOR : TRACK_COLOR);
  }
}

void drawDigits(int column, int value, uint16_t color) {
  char text[4];
  snprintf(text, sizeof(text), "%02d", value);
  tft.setTextColor(color, BACKGROUND);
  tft.setCursor(DIGITS_X + column * 6 * DIGITS_SIZE, DIGITS_Y);
  tft.print(text);
}

void drawColons(uint16_t color) {
  tft.setTextColor(color, BACKGROUND);
  tft.setCursor(DIGITS_X + 2 * 6 * DIGITS_SIZE, DIGITS_Y);
  tft.print(':');
  tft.setCursor(DIGITS_X + 5 * 6 * DIGITS_SIZE, DIGITS_Y);
  tft.print(':');
}

// The countdown replaces the face while a session runs and the board is idle, and during the
// alarm. Recording, waiting and speaking still show faces.
bool focusViewWanted(uint32_t now) {
  if (focusKind == FocusKind::Idle) return false;
  if (focusKind == FocusKind::Done && alarmRinging) return true;
  if (state != State::Idle) return false;
  return !(resultFace != Face::Idle && now - resultSince < RESULT_FACE_MS);
}

void drawFocusView(uint32_t now) {
  const bool done = focusKind == FocusKind::Done;
  const uint32_t leftMs = focusRemainingMs(now);
  const uint32_t seconds = (leftMs + 999) / 1000;
  const int elapsed =
      (done || !focusTotalMs)
          ? 0
          : static_cast<int>(uint64_t(focusTotalMs - leftMs) * RING_SEGMENTS / focusTotalMs);
  // The ring flashes when the time is up. Paused sessions blink the digits instead.
  const bool lit = !done || (((now - focusDoneAt) / 400) & 1) == 0;
  const bool visible = focusKind != FocusKind::Paused || ((now / 600) & 1) == 0;
  if (!focusOnScreen || focusViewDirty) {
    tft.fillScreen(BACKGROUND);
    focusOnScreen = true;
    focusViewDirty = false;
    ringElapsed = -1;
    shownHours = shownMinutes = shownSeconds = -1;
    digitsVisible = visible;
    tft.setTextSize(DIGITS_SIZE);
    tft.setTextWrap(false);
    drawColons(visible ? COLON_COLOR : BACKGROUND);
  }
  if (ringElapsed < 0 || elapsed < ringElapsed || lit != ringLit) {
    drawRing(elapsed, lit);
  } else if (elapsed > ringElapsed) {
    for (int i = ringElapsed; i < elapsed; ++i) drawRingSegment(i, TRACK_COLOR);
  }
  ringElapsed = elapsed;
  ringLit = lit;
  const int hours = seconds / 3600;
  const int minutes = seconds % 3600 / 60;
  const int secs = seconds % 60;
  const bool all = visible != digitsVisible;
  if (all) {
    digitsVisible = visible;
    drawColons(visible ? COLON_COLOR : BACKGROUND);
  }
  if (all || hours != shownHours) drawDigits(0, hours, visible ? HOURS_COLOR : BACKGROUND);
  if (all || minutes != shownMinutes) drawDigits(3, minutes, visible ? MINUTES_COLOR : BACKGROUND);
  if (all || secs != shownSeconds) drawDigits(6, secs, visible ? SECONDS_COLOR : BACKGROUND);
  shownHours = hours;
  shownMinutes = minutes;
  shownSeconds = secs;
}

// Back to faces: clear the countdown, and make the face cache match the black panel.
void leaveFocusView() {
  tft.fillScreen(BACKGROUND);
  focusOnScreen = false;
  shownFace = Face::Count;
  shownBar = 0;
  stripColor = BACKGROUND;  // The next face refills the strip with its pastel.
  displayDirty = true;
}

// Faces only, never text. While Wi-Fi or the server connects, the state is Idle, so the idle
// face shows; the device log says what is happening.
void updateDisplay() {
  const uint32_t now = millis();
  if (focusViewWanted(now)) {
    drawFocusView(now);
    return;
  }
  if (focusOnScreen) leaveFocusView();
  const Face face = currentFace(now);
  if (face != shownFace) {
    // Blend from what is on screen. The first face after a clear just appears.
    fromFace = shownFace == Face::Count ? face : shownFace;
    blending = shownFace != Face::Count;
    shownFace = face;
    faceSince = now;
    displayDirty = true;
  }
  const int bar = state == State::Recording
                      ? static_cast<int>(SCREEN_WIDTH * micSamples.load() / RECORDING_SAMPLES)
                      : 0;
  const bool full = displayDirty || (blending && now - drawnAt >= BLEND_FRAME_MS) ||
                    (face == Face::Processing && now - drawnAt >= SPIN_FRAME_MS);
  // SPI writes block this task only. The audio task preempts it, so mic and speaker never wait.
  if (full) {
    drawFace(face, now, true);
  } else if (face != Face::Processing && now - animAt >= ANIM_FRAME_MS) {
    drawFace(face, now, false);
  }
  if (bar != shownBar) drawBar(bar);
  displayDirty = false;
}

void setState(State next) {
  state = next;
  displayDirty = true;
}

bool focusActive() { return focusKind == FocusKind::Running || focusKind == FocusKind::Paused; }

void startAlarm() {
  alarmPending = false;
  alarmRinging = true;
  focusDoneAt = millis();
  playbackStop = false;
  setState(State::Speaking);
  const AudioCommand command{AudioJob::Beep, 0};
  xQueueSend(audioCommands, &command, portMAX_DELAY);
}

void cancelFocus(const char *why) {
  if (focusKind == FocusKind::Idle) return;
  deviceLog("Focus session %s.", why);
  focusKind = FocusKind::Idle;
  alarmPending = false;
  if (alarmRinging) playbackStop = true;
}

void applyFocus(FocusAction action, uint32_t seconds) {
  const uint32_t now = millis();
  switch (action) {
    case FocusAction::Start:
      if (!seconds || seconds > FOCUS_MAX_SECONDS) {
        deviceLog("Ignored focus start of %lu s.", static_cast<unsigned long>(seconds));
        return;
      }
      focusTotalMs = seconds * 1000;
      focusEndsAt = now + focusTotalMs;
      focusKind = FocusKind::Running;
      alarmPending = false;
      focusViewDirty = true;
      deviceLog("Focus session started: %lu s.", static_cast<unsigned long>(seconds));
      break;
    case FocusAction::Pause:
      if (focusKind == FocusKind::Running) {
        focusLeftMs = focusRemainingMs(now);
        focusKind = FocusKind::Paused;
        deviceLog("Focus session paused.");
      }
      break;
    case FocusAction::Resume:
      if (focusKind == FocusKind::Paused) {
        focusEndsAt = now + focusLeftMs;
        focusKind = FocusKind::Running;
        deviceLog("Focus session resumed.");
      }
      break;
    case FocusAction::Stop:
      cancelFocus("stopped");
      break;
  }
}

// Ends a finished timer, starts the alarm when the speaker is free, and publishes the state
// the server asks for with each recording.
void updateFocus(uint32_t now) {
  if (focusKind == FocusKind::Running && focusRemainingMs(now) == 0) {
    focusKind = FocusKind::Done;
    alarmPending = true;
    focusViewDirty = true;
    deviceLog("Focus session finished.");
  }
  if (alarmPending && state == State::Idle) startAlarm();
  if (focusKind == FocusKind::Done && !alarmPending && !alarmRinging &&
      now - focusDoneAt >= FOCUS_DONE_MS) {
    focusKind = FocusKind::Idle;
  }
  focusReportKind.store(focusKind == FocusKind::Running  ? 1
                        : focusKind == FocusKind::Paused ? 2
                                                         : 0);
  focusReportSeconds.store(focusActive() ? (focusRemainingMs(now) + 999) / 1000 : 0);
}

void startRecording() {
  if (!connected.load()) {
    deviceLog("Wait for the ASR connection.");
    return;
  }
  if (state != State::Idle) {
    deviceLog("A recording or response is already in progress.");
    return;
  }
  deviceLog("Starting recording, RSSI %d dBm", WiFi.RSSI());
  micSamples = 0;
  micStop = MicStop::None;
  resultFace = Face::Idle;
  hintFace = Face::Count;
  setState(State::Recording);
  const AudioCommand command{AudioJob::Record, 0};
  xQueueSend(audioCommands, &command, portMAX_DELAY);
}

void stopRecording() {
  if (micSamples.load() >= MIN_SAMPLES) {
    micStop = MicStop::Finish;
  } else {
    deviceLog("Record at least 0.4 seconds before stopping.");
  }
}

// Ends a recording or wait that can't complete. A reply that is playing keeps playing.
void failRecording() {
  if (state == State::Recording) micStop = MicStop::Abort;
  if (state == State::Recording || state == State::Waiting) {
    showResult(Face::Error);
    setState(State::Idle);
  }
}

void startPlayback(uint32_t bytes) {
  deviceLog("Playing reply: %u ms", static_cast<unsigned>(bytes / 2 * 1000 / SAMPLE_RATE));
  playbackStop = false;
  setState(State::Speaking);
  const AudioCommand command{AudioJob::Play, bytes};
  xQueueSend(audioCommands, &command, portMAX_DELAY);
}

void onReply(const UiEvent &event) {
  const int32_t intent = event.value;
  const Face hint = hintFace;
  hintFace = Face::Count;
  if (intent >= 0 && intent <= static_cast<int32_t>(IntentId::ScheduleReminder)) {
    deviceLog("Intent %ld: %s", static_cast<long>(intent), INTENT_NAMES[intent]);
    showResult(hint != Face::Count ? hint : INTENT_FACES[intent]);
  } else if (intent == static_cast<int32_t>(IntentId::None)) {
    deviceLog("No intent (%d)", static_cast<int>(IntentId::None));
    showResult(hint != Face::Count ? hint : Face::Clarification);
  } else {
    deviceLog("Unexpected ASR reply.");
    showResult(Face::Error);
  }
  if (state == State::Waiting) {
    setState(State::Idle);
    if (event.dropped) {
      deviceLog("Reply longer than the %u-byte buffer. Dropped %u bytes.",
                static_cast<unsigned>(replyCapacity), static_cast<unsigned>(event.dropped));
    }
    if (event.bytes >= 2) startPlayback(event.bytes & ~1u);
  } else if (state == State::Recording) {
    // An early response means the server rejected the current recording.
    deviceLog("Resetting ASR connection after an early reply or response timeout.");
    micStop = MicStop::Abort;
    sendNet(NetCommand::Disconnect);
    setState(State::Idle);
  }
}

// A due reminder from the server: play it like a reply, or say busy so the server retries.
void onRemind(const UiEvent &event) {
  if (state != State::Idle || alarmPending) {
    deviceLog("Reminder %ld arrived while busy. The server will retry.",
              static_cast<long>(event.value));
    sendNet(NetCommand::RemindBusy);
    return;
  }
  deviceLog("Reminder %ld", static_cast<long>(event.value));
  if (event.dropped) {
    deviceLog("Reminder longer than the %u-byte buffer. Dropped %u bytes.",
              static_cast<unsigned>(replyCapacity), static_cast<unsigned>(event.dropped));
  }
  sendNet(NetCommand::RemindOk);
  showResult(Face::ReminderSet);
  if (event.bytes >= 2) startPlayback(event.bytes & ~1u);
}

// Logs the least free stack each task has had so far, once per label per boot.
void logStacks(const char *when) {
  deviceLog("Stack free %s: net %u of %lu B, audio %u of %lu B, ui %u of %u B", when,
            static_cast<unsigned>(uxTaskGetStackHighWaterMark(netHandle)),
            static_cast<unsigned long>(NET_STACK),
            static_cast<unsigned>(uxTaskGetStackHighWaterMark(audioHandle)),
            static_cast<unsigned long>(AUDIO_STACK),
            static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
            static_cast<unsigned>(CONFIG_ARDUINO_LOOP_STACK_SIZE));
}

void handleEvent(const UiEvent &event) {
  static bool loggedConnect = false;
  static bool loggedReply = false;
  switch (event.type) {
    case Event::Connected:
      displayDirty = true;
      if (!loggedConnect) {
        loggedConnect = true;
        logStacks("after connect");
      }
      break;
    case Event::Disconnected:
    case Event::SendFailed:
      failRecording();
      break;
    case Event::MicStarted:
      if (state == State::Recording) {
        deviceLog("Recording for up to 5 seconds. Press again or enter s to stop early.");
      }
      break;
    case Event::MicFailed:
      deviceLog("%s", MIC_ERRORS[event.value]);
      // Audio already sent has to be dropped by the server, which happens on disconnect.
      if (state == State::Recording && event.value == MicReadFailed) {
        sendNet(NetCommand::Disconnect);
      }
      failRecording();
      break;
    case Event::MicDone:
      if (event.bytes) {
        deviceLog("Wi-Fi fell behind. Dropped %u ms of audio.",
                  static_cast<unsigned>(event.bytes / 32));
      }
      if (event.value && state == State::Recording) {
        waitingSince = millis();
        setState(State::Waiting);
        deviceLog("Waiting for transcription...");
      }
      break;
    case Event::Reply:
      onReply(event);
      break;
    case Event::Focus:
      applyFocus(static_cast<FocusAction>(event.value), event.bytes);
      break;
    case Event::Remind:
      onRemind(event);
      break;
    case Event::FaceHint:
      hintFace = static_cast<Face>(event.value);
      break;
    case Event::BeepDone:
      alarmRinging = false;
      if (event.value) deviceLog("Speaker I2S failed. Check the MAX98357A pins.");
      setState(State::Idle);
      break;
    case Event::PlaybackDone:
      if (event.value) {
        deviceLog("Speaker I2S failed. Check the MAX98357A pins.");
        showResult(Face::Error);
      } else {
        resultFace = Face::Idle;  // The face ends with the speech.
      }
      setState(State::Idle);
      if (!loggedReply) {
        loggedReply = true;
        logStacks("after first reply");
      }
      break;
  }
}

enum class ButtonAction : uint8_t { None, Press, LongHold };

// A press acts at once. While a focus session is active it acts on release instead, so holding
// the button for FOCUS_CANCEL_HOLD_MS can cancel the session without starting a recording.
// The button pulls BUTTON_PIN to GND.
ButtonAction buttonAction() {
  static int stable = HIGH;
  static int last = HIGH;
  static uint32_t changedAt = 0;
  static uint32_t pressedAt = 0;
  static bool handled = false;
  const int reading = digitalRead(BUTTON_PIN);
  const uint32_t now = millis();
  if (reading != last) {
    last = reading;
    changedAt = now;
  }
  if (reading != stable && now - changedAt >= DEBOUNCE_MS) {
    stable = reading;
    if (stable == LOW) {
      pressedAt = now;
      handled = !focusActive();
      return handled ? ButtonAction::Press : ButtonAction::None;
    }
    if (!handled) {
      handled = true;
      return ButtonAction::Press;
    }
    return ButtonAction::None;
  }
  if (stable == LOW && !handled && focusActive() && now - pressedAt >= FOCUS_CANCEL_HOLD_MS) {
    handled = true;
    return ButtonAction::LongHold;
  }
  return ButtonAction::None;
}

void onButton() {
  deviceLog("Button pressed");
  if (state == State::Idle) {
    startRecording();
  } else if (state == State::Recording) {
    stopRecording();
  } else if (state == State::Speaking) {
    playbackStop = true;
    deviceLog("Stopping the reply.");
  } else {
    deviceLog("Still waiting for the reply.");
  }
}
}  // namespace

void setup() {
  logLock = xSemaphoreCreateMutex();
  uiEvents = xQueueCreate(16, sizeof(UiEvent));
  audioCommands = xQueueCreate(4, sizeof(AudioCommand));
  netCommands = xQueueCreate(4, sizeof(NetCommand));
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  SPI.begin(TFT_SCLK, -1, TFT_MOSI, -1);  // GPIO 13 (MISO) stays free.
  tft.init(240, 320);
  tft.setRotation(1);  // Landscape, 320x240.
  tft.setSPISpeed(TFT_SPI_HZ);
  tft.fillScreen(BACKGROUND);
  deviceLog("Boot, reset reason: %s", resetReason());
  microphone.setTimeout(100);
  speaker.setTimeout(500);
  if (psramFound()) {
    replyAudio = static_cast<uint8_t *>(ps_malloc(REPLY_MAX_BYTES));
    replyCapacity = replyAudio ? REPLY_MAX_BYTES : 0;
    micAudio = static_cast<uint8_t *>(ps_malloc(MIC_BUFFER_BYTES));
    micCapacity = micAudio ? MIC_BUFFER_BYTES : 0;
    faceFrame = static_cast<uint16_t *>(ps_malloc(face::W * face::H * sizeof(uint16_t)));
  }
  if (!replyAudio || !micAudio) {
    if (!replyAudio) {
      replyAudio = static_cast<uint8_t *>(malloc(REPLY_FALLBACK_BYTES));
      replyCapacity = replyAudio ? REPLY_FALLBACK_BYTES : 0;
    }
    if (!micAudio) {
      micAudio = static_cast<uint8_t *>(malloc(MIC_FALLBACK_BYTES));
      micCapacity = micAudio ? MIC_FALLBACK_BYTES : 0;
    }
    deviceLog("No PSRAM. Replies are cut to %u ms and Wi-Fi may fall behind after %u ms of "
              "audio. Enable PSRAM under Tools.",
              static_cast<unsigned>(replyCapacity * 1000 / (SAMPLE_RATE * 2)),
              static_cast<unsigned>(micCapacity * 1000 / (SAMPLE_RATE * 2)));
  }
  if (!micAudio || !replyAudio) {
    deviceLog("Out of memory for audio buffers. Halting.");
    for (;;) delay(1000);
  }
  if (!faceFrame) deviceLog("No PSRAM for the face frame. Faces are off.");
  deviceLog("Connecting to Wi-Fi and ASR server...");
  xTaskCreatePinnedToCore(audioTask, "audio", AUDIO_STACK, nullptr, AUDIO_PRIORITY,
                          &audioHandle, AUDIO_CORE);
  xTaskCreatePinnedToCore(netTask, "net", NET_STACK, nullptr, NET_PRIORITY, &netHandle,
                          NET_CORE);
}

void loop() {
  UiEvent event;
  while (xQueueReceive(uiEvents, &event, 0) == pdTRUE) handleEvent(event);
  if (state == State::Waiting && millis() - waitingSince >= REPLY_TIMEOUT_MS) {
    deviceLog("Resetting ASR connection after an early reply or response timeout.");
    sendNet(NetCommand::Disconnect);
    failRecording();
  }
  switch (buttonAction()) {
    case ButtonAction::Press:
      onButton();
      break;
    case ButtonAction::LongHold:
      cancelFocus("cancelled by button hold");
      break;
    case ButtonAction::None:
      break;
  }
  while (Serial.available()) {
    const int command = Serial.read();
    if (command == 'r') {
      startRecording();
    } else if (command == 's' && state == State::Recording) {
      stopRecording();
    }
  }
  updateFocus(millis());
  uiIdle.store(state == State::Idle && !alarmPending);
  updateDisplay();
  vTaskDelay(pdMS_TO_TICKS(UI_PERIOD_MS));
}
