// FortCluckGateway.ino - ESP32 alert gateway for Fort Cluck.
//
// The Nucleo sends alerts over a 3-wire serial link (gw_proto.h). This board
// puts each one on the internet:
//   every alert  -> your phone, through ntfy (free app, no account needed)
//   urgent alert -> also spoken by Alexa, through Voice Monkey
// and only then replies "K" (delivered). No K = the Nucleo keeps the alert and
// sends it again, so Wi-Fi outages delay alerts but never lose them.
//
// Board: "ESP32 Dev Module" (Espressif "esp32" board package, 3.x).
// Put your Wi-Fi and account details in secrets.h, NOT in this file.
//
// USB Serial Monitor at 115200 shows everything this board does, and takes:
//   p = test phone   v = test Alexa   s = status   h = help
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include "gw_proto.h"
#include "secrets.h"

// ---- wiring ------------------------------------------------------------------
const int      kLinkRx   = 16;     // <- Nucleo PC10 (CN7 pin 1)
const int      kLinkTx   = 17;     // -> Nucleo PC11 (CN7 pin 2)
const uint32_t kLinkBaud = 115200; // must match GW_BAUD on the Nucleo
const int      kLedPin   = 2;      // on-board LED on most DevKit boards: on = Wi-Fi up

// ---- behaviour ---------------------------------------------------------------
const uint32_t kWifiRetryMs    = 20000; // restart the Wi-Fi join if still offline after this
const uint16_t kHttpTimeoutMs  = 4000;  // per request; keep the total under the Nucleo's 8 s ACK wait
const uint8_t  kAlexaMaxTries  = 3;     // after this, the phone alone counts as delivered

HardwareSerial Link(1);
Preferences    prefs;

uint32_t lastDelivered = 0;   // kept in flash: survives resets and power cuts
uint32_t badLines = 0, delivered = 0, duplicates = 0, held = 0;

// One alert can need two posts. If the phone post worked but Alexa failed, the
// Nucleo resends the same alert: remember what already went out so the phone
// doesn't get it twice.
uint32_t partSeq = 0;
bool     partPhone = false, partAlexa = false;
uint8_t  alexaTries = 0;

// ---- small helpers -------------------------------------------------------------
static void sendReply(char type, uint32_t seq) {
  char out[gw::kLineMax];
  if (!gw::buildReply(out, sizeof(out), type, seq)) return;
  Link.print(out);
  Link.print('\n');
  Serial.printf("  -> Nucleo: %s\n", out);
}

static bool wifiUp() { return WiFi.status() == WL_CONNECTED; }

// The text arrives already cleaned by the Nucleo (no quotes or backslashes),
// but escape anyway so a bad line can never break the JSON.
static String jsonEscape(const char* s) {
  String o;
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') o += '\\';
    if (*s >= ' ') o += *s;
  }
  return o;
}

// title/priority/tags are ntfy headers; pass nullptr to leave them out.
static bool httpPost(const String& url, const String& body, const char* contentType,
                     const char* title, const char* priority, const char* tags) {
  WiFiClientSecure tls;
  tls.setInsecure();   // skip certificate checks: fine for this project, see README
  HTTPClient http;
  http.setConnectTimeout(kHttpTimeoutMs);
  http.setTimeout(kHttpTimeoutMs);
  if (!http.begin(tls, url)) {
    Serial.println("  ! could not start the request");
    return false;
  }
  http.addHeader("Content-Type", contentType);
  if (title)    http.addHeader("Title", title);
  if (priority) http.addHeader("Priority", priority);
  if (tags)     http.addHeader("Tags", tags);
  int code = http.POST(body);
  if (code < 200 || code >= 300) {
    Serial.printf("  ! HTTP %d %s\n", code, code > 0 ? http.getString().c_str() : http.errorToString(code).c_str());
  }
  http.end();
  return code >= 200 && code < 300;
}

// ---- the two destinations ----------------------------------------------------
static bool postPhone(bool urgent, const char* text) {
  String url = String("https://ntfy.sh/") + NTFY_TOPIC;
  bool ok = httpPost(url, String(text), "text/plain",
                     "Fort Cluck",
                     urgent ? "urgent" : "low",
                     urgent ? "rotating_light,chicken" : "chicken");
  Serial.printf("  phone (ntfy): %s\n", ok ? "sent" : "FAILED");
  return ok;
}

static bool alexaConfigured() { return VM_TOKEN[0] != 0 && VM_DEVICE[0] != 0; }

static bool postAlexa(const char* text) {
  String body = String("{\"token\":\"") + VM_TOKEN +
                "\",\"device\":\"" + VM_DEVICE +
                "\",\"speech\":\"" + jsonEscape(text) + "\"}";
  bool ok = httpPost("https://api-v3.voicemonkey.io/announce", body, "application/json",
                     nullptr, nullptr, nullptr);
  Serial.printf("  Alexa (Voice Monkey): %s\n", ok ? "sent" : "FAILED");
  return ok;
}

// ---- one alert from the Nucleo -----------------------------------------------
static void handleAlert(const gw::Frame& f) {
  Serial.printf("alert #%lu (%s): %s\n", (unsigned long)f.seq, f.urgent ? "urgent" : "routine", f.text);

  switch (gw::decide(lastDelivered, f)) {
    case gw::Duplicate:
      duplicates++;
      Serial.println("  already delivered (resend): confirming again, posting nothing");
      sendReply('K', f.seq);
      return;
    case gw::OutOfOrder:
      Serial.printf("  expected #%lu: asking the Nucleo to renumber\n", (unsigned long)lastDelivered + 1);
      sendReply('S', lastDelivered);
      return;
    case gw::Deliver:
      break;
  }

  if (!wifiUp()) {
    held++;
    Serial.println("  no Wi-Fi: not confirming, the Nucleo keeps it and will resend");
    return;
  }
  if (partSeq != f.seq) {
    partSeq = f.seq;
    partPhone = partAlexa = false;
    alexaTries = 0;
  }

  if (!partPhone) partPhone = postPhone(f.urgent, f.text);

  bool wantAlexa = f.urgent && alexaConfigured();
  if (wantAlexa && !partAlexa && alexaTries < kAlexaMaxTries) {
    alexaTries++;
    partAlexa = postAlexa(f.text);
    if (!partAlexa && alexaTries >= kAlexaMaxTries)
      Serial.println("  Alexa failed 3 times: the phone alert will have to do");
  }
  bool alexaDone = !wantAlexa || partAlexa || alexaTries >= kAlexaMaxTries;

  if (partPhone && alexaDone) {
    lastDelivered = f.seq;
    prefs.putUInt("last", lastDelivered);   // write BEFORE confirming
    delivered++;
    sendReply('K', f.seq);
  } else {
    held++;
    Serial.println("  not fully delivered yet: no confirm, the Nucleo will resend");
  }
}

static void handleLine(const char* line) {
  gw::Frame f;
  if (!gw::parse(line, f)) {
    badLines++;
    Serial.printf("bad line ignored: \"%s\"\n", line);
    return;
  }
  if (f.type == 'H') {
    Serial.println("Nucleo says hello");
    sendReply('S', lastDelivered);
  } else if (f.type == 'A') {
    handleAlert(f);
  }
}

// ---- Wi-Fi -------------------------------------------------------------------
static uint32_t wifiTry = 0;
static bool     wifiWas = false;

static void wifiStart() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  wifiTry = millis();
  Serial.printf("Wi-Fi: joining \"%s\" ...\n", WIFI_SSID);
}

static void wifiService() {
  bool up = wifiUp();
  if (up != wifiWas) {
    wifiWas = up;
    if (up) Serial.printf("Wi-Fi: connected, IP %s, signal %d dBm\n", WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
    else    Serial.println("Wi-Fi: lost (alerts will wait on the Nucleo)");
    digitalWrite(kLedPin, up ? HIGH : LOW);
  }
  if (!up && millis() - wifiTry > kWifiRetryMs) {
    Serial.println("Wi-Fi: still offline, trying again (2.4 GHz network? right password?)");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    wifiTry = millis();
  }
}

// ---- USB Serial Monitor commands (bring-up tests without the Nucleo) ---------
static void printStatus() {
  Serial.printf("status: Wi-Fi %s, last delivered #%lu, delivered %lu, resends confirmed %lu, held %lu, bad lines %lu, Alexa %s\n",
                wifiUp() ? "up" : "DOWN", (unsigned long)lastDelivered, (unsigned long)delivered,
                (unsigned long)duplicates, (unsigned long)held, (unsigned long)badLines,
                alexaConfigured() ? "configured" : "NOT configured (secrets.h)");
}

static void handleKey(char k) {
  switch (k) {
    case 'p': if (wifiUp()) postPhone(true, "Fort Cluck gateway test (phone)."); else Serial.println("no Wi-Fi yet"); break;
    case 'v': if (wifiUp()) postAlexa("Fort Cluck gateway test."); else Serial.println("no Wi-Fi yet"); break;
    case 's': printStatus(); break;
    case 'h': case '?': Serial.println("p = test phone  v = test Alexa  s = status"); break;
    default: break;
  }
}

// ---- Arduino entry points -----------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(kLedPin, OUTPUT);
  digitalWrite(kLedPin, LOW);
  Serial.println("\nFort Cluck gateway");

  prefs.begin("fortcluck", false);
  lastDelivered = prefs.getUInt("last", 0);
  Serial.printf("last delivered alert: #%lu\n", (unsigned long)lastDelivered);

  Link.begin(kLinkBaud, SERIAL_8N1, kLinkRx, kLinkTx);
  sendReply('S', lastDelivered);   // tell a running Nucleo where we are
  wifiStart();
  printStatus();
}

void loop() {
  static char    line[gw::kLineMax];
  static uint8_t len = 0;

  while (Link.available() > 0) {
    char c = (char)Link.read();
    if (c == '\n') {
      line[len] = 0;
      if (len > 0) handleLine(line);
      len = 0;
    } else if (c != '\r') {
      if (len < sizeof(line) - 1) line[len++] = c;
      else len = 0;   // too long: garbage, start over
    }
  }
  while (Serial.available() > 0) handleKey((char)Serial.read());
  wifiService();
  delay(5);
}
