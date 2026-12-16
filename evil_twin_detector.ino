// Rogue Wi-Fi / Evil Twin Detector - Fast Telegram Control (No Physical Buttons Needed)
// Board: ESP32 dev module | Libraries: Adafruit SSD1306, Adafruit GFX
// Put this file in a folder named: evil_twin_detector_pick
//
// Pins: OLED SDA=21, SCL=22 | green LED=25 | red/alert LED=26 | passive buzzer=27
// (No push buttons needed — control everything from Telegram /menu!)

#include <WiFi.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Preferences.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>

// =========================================================================
// >>> PUT YOUR TELEGRAM BOT & HOTSPOT CREDENTIALS HERE <<<
// Tip: Use your phone's mobile hotspot as HOME_SSID so it works everywhere.
//      No need to "Pick" your hotspot anymore — it connects automatically!
// =========================================================================
const char* HOME_SSID = "YOUR_HOTSPOT_SSID";
const char* HOME_PASS = "YOUR_HOTSPOT_PASS";
const char* BOT_TOKEN = "YOUR_BOT_TOKEN";   // From @BotFather on Telegram
const char* CHAT_ID   = "YOUR_CHAT_ID";     // From @userinfobot on Telegram
const char* GEMINI_API_KEY = "YOUR_GEMINI_API_KEY"; // Optional: From Google AI Studio
// =========================================================================

#define PIN_OK     25
#define PIN_ALERT  26
#define PIN_BUZZER 27

#define MAX_TRUSTED         32
#define MAX_CAND            32
#define SCAN_INTERVAL_MS    5000UL     // Scan every 5 seconds
#define TG_POLL_INTERVAL_MS 2000UL     // Fast 2-second Telegram polling while connected
#define ALERT_STREAK        2          // Require 2 consecutive rogue scans before alerting
#define SEND_COOLDOWN_MS    300000UL   // 5 min cooldown after a Telegram alert
#define RETRY_COOLDOWN_MS   30000UL    // 30s cooldown if Telegram send failed
#define IGNORE_DURATION_MS  1800000UL  // 30 min mute when "Ignore" is tapped

#define AUTO_RESET_DAYS     30
#define AUTO_RESET_SEC      ((int64_t)AUTO_RESET_DAYS * 86400LL)

struct Trusted {
  char    ssid[33];
  uint8_t bssid[6];
  uint8_t auth;
};

struct Candidate {
  char    ssid[33];
  uint8_t bssid[6];
  int     rssi;
  uint8_t channel;
  uint8_t auth;
  bool    dupSsid;
};

Adafruit_SSD1306 display(128, 64, &Wire, -1);
Preferences prefs;
WiFiClientSecure tgClient;
HTTPClient tgHttp;

Trusted trusted[MAX_TRUSTED];
int trustedCount = 0;
int64_t savedAtEpoch = 0;

Candidate cand[MAX_CAND];
int candCount = 0;

unsigned long lastScanMs = 0;
unsigned long lastPollMs = 0;
unsigned long lastResetCheckMs = 0;
unsigned long lastWifiAttemptMs = 0;

int streak = 0;
bool everSent = false;
unsigned long lastSent = 0;
bool everTried = false;
unsigned long lastTried = 0;
bool ignoring = false;
unsigned long ignoreStartMs = 0;
bool timeSynced = false;

bool hasLastAlert = false;
char lastAlertSsid[33] = "";
uint8_t lastAlertBssid[6] = {0};
uint8_t lastAlertAuth = 0;
char lastSentSsid[33] = "";
uint8_t lastSentBssid[6] = {0};
int64_t nextUpdateOffset = 0;

// ---------- helpers ----------

String macToString(const uint8_t *m) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
           m[0], m[1], m[2], m[3], m[4], m[5]);
  return String(buf);
}

String shortMac(const uint8_t *m) {
  char buf[9];
  snprintf(buf, sizeof(buf), "..:%02X:%02X", m[4], m[5]);
  return String(buf);
}

bool isRandomMac(const uint8_t *m) {
  return (m[0] & 0x02) != 0;
}

void show(const char *l1, const String &l2 = "", const String &l3 = "", const String &l4 = "") {
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);  display.println(l1);
  display.setCursor(0, 16); display.println(l2);
  display.setCursor(0, 32); display.println(l3);
  display.setCursor(0, 48); display.println(l4);
  display.display();
}

void beep(int ms) {
  unsigned long end = millis() + ms;
  while (millis() < end) {
    digitalWrite(PIN_BUZZER, HIGH);
    delayMicroseconds(250);
    digitalWrite(PIN_BUZZER, LOW);
    delayMicroseconds(250);
  }
}

const char *authName(uint8_t a) {
  switch (a) {
    case WIFI_AUTH_OPEN:            return "OPEN";
    case WIFI_AUTH_WEP:             return "WEP";
    case WIFI_AUTH_WPA_PSK:         return "WPA";
    case WIFI_AUTH_WPA2_PSK:        return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA/2";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "ENT";
    case WIFI_AUTH_WPA3_PSK:        return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA2/3";
    default:                        return "OTHER";
  }
}

// ---------- storage & 30-day auto-reset ----------

void loadTrusted() {
  prefs.begin("trusted", true);
  trustedCount = prefs.getInt("count", 0);
  if (trustedCount > MAX_TRUSTED || trustedCount < 0) trustedCount = 0;
  if (trustedCount > 0) prefs.getBytes("list", trusted, trustedCount * sizeof(Trusted));
  savedAtEpoch = prefs.getLong64("savedAt", 0);
  prefs.end();
}

void saveTrusted() {
  time_t now = time(nullptr);
  if (trustedCount == 0) {
    savedAtEpoch = 0;
  } else if (savedAtEpoch == 0 && now > 1700000000) {
    savedAtEpoch = (int64_t)now;
  }

  prefs.begin("trusted", false);
  prefs.putInt("count", trustedCount);
  prefs.putLong64("savedAt", savedAtEpoch);
  if (trustedCount > 0) {
    prefs.putBytes("list", trusted, trustedCount * sizeof(Trusted));
  } else {
    prefs.remove("list");
  }
  prefs.end();
}

void syncNtpOnce() {
  if (timeSynced || WiFi.status() != WL_CONNECTED) return;
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  unsigned long t = millis();
  while (time(nullptr) < 1700000000 && millis() - t < 2000) delay(50);
  time_t now = time(nullptr);
  if (now > 1700000000) {
    timeSynced = true;
    if (trustedCount > 0 && savedAtEpoch == 0) {
      savedAtEpoch = (int64_t)now;
      prefs.begin("trusted", false);
      prefs.putLong64("savedAt", savedAtEpoch);
      prefs.end();
    }
  }
}

bool isTrustedSsid(const String &ssid) {
  for (int i = 0; i < trustedCount; i++)
    if (ssid == trusted[i].ssid) return true;
  return false;
}

int findTrusted(const String &ssid, const uint8_t *bssid) {
  for (int i = 0; i < trustedCount; i++)
    if (ssid == trusted[i].ssid && memcmp(bssid, trusted[i].bssid, 6) == 0) return i;
  return -1;
}

bool removeTrustedAt(int idx) {
  if (idx < 0 || idx >= trustedCount) return false;
  for (int i = idx; i < trustedCount - 1; i++) {
    trusted[i] = trusted[i + 1];
  }
  trustedCount--;
  saveTrusted();
  streak = 0;
  return true;
}

String getTrustedMacForSsid(const String &ssid) {
  for (int i = 0; i < trustedCount; i++)
    if (ssid == trusted[i].ssid) return macToString(trusted[i].bssid);
  return "Unknown";
}

String normalizeSsidBase(const String &raw) {
  String s = raw;
  s.trim();
  s.toLowerCase();

  const char* suffixes[] = {
    "_2.4ghz", "-2.4ghz", " 2.4ghz", "_2.4g", "-2.4g", " 2.4g", "_24g", "-24g",
    "_5ghz", "-5ghz", " 5ghz", "_5g", "-5g", " 5g",
    "_guest", "-guest", " guest", "_ext", "-ext", " ext",
    "_free", "-free", " free", "_wifi", "-wifi", " wifi", "_plus", "-plus"
  };
  bool changed = true;
  while (changed) {
    changed = false;
    for (size_t k = 0; k < sizeof(suffixes) / sizeof(suffixes[0]); k++) {
      String suf = suffixes[k];
      if (s.endsWith(suf) && s.length() > suf.length() + 2) {
        s = s.substring(0, s.length() - suf.length());
        s.trim();
        changed = true;
        break;
      }
    }
  }

  String clean = "";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (isalnum((unsigned char)c)) clean += c;
  }
  return clean;
}

int levenshteinDist(const String &a, const String &b) {
  int la = a.length();
  int lb = b.length();
  if (la > 32) la = 32;
  if (lb > 32) lb = 32;
  int dp[33];
  for (int j = 0; j <= lb; j++) dp[j] = j;
  for (int i = 1; i <= la; i++) {
    int prev = dp[0];
    dp[0] = i;
    for (int j = 1; j <= lb; j++) {
      int cur = dp[j];
      int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
      int ins = dp[j] + 1;
      int del = dp[j - 1] + 1;
      int sub = prev + cost;
      int m = ins < del ? ins : del;
      dp[j] = m < sub ? m : sub;
      prev = cur;
    }
  }
  return dp[lb];
}

int findLookalikeTrusted(const String &ssid) {
  if (isTrustedSsid(ssid)) return -1;
  String candBase = normalizeSsidBase(ssid);
  if (candBase.length() < 4) return -1;

  for (int i = 0; i < trustedCount; i++) {
    String savedBase = normalizeSsidBase(String(trusted[i].ssid));
    if (savedBase.length() < 4) continue;

    if (candBase == savedBase) return i;

    int maxLen = candBase.length() > savedBase.length() ? candBase.length() : savedBase.length();
    int diff = abs((int)candBase.length() - (int)savedBase.length());
    if (maxLen >= 5 && diff <= 1 && levenshteinDist(candBase, savedBase) <= 1) return i;
    if (maxLen >= 7 && diff <= 2 && levenshteinDist(candBase, savedBase) <= 2) return i;
  }
  return -1;
}

void clearTrusted(const char *title = "List cleared") {
  trustedCount = 0;
  savedAtEpoch = 0;
  saveTrusted();
  streak = 0;
  hasLastAlert = false;
  ignoring = false;
  digitalWrite(PIN_OK, LOW);
  digitalWrite(PIN_ALERT, LOW);
  show(title, "Send /menu on", "Telegram to", "add Wi-Fi APs");
  Serial.println(String(title) + " - Trusted list cleared");
  beep(300);
}

void checkAutoReset() {
  if (trustedCount == 0 || savedAtEpoch == 0) return;
  time_t now = time(nullptr);
  if (now > 1700000000 && ((int64_t)now - savedAtEpoch) >= AUTO_RESET_SEC) {
    clearTrusted("30-Day Auto Reset");
  }
}

// ---------- Wi-Fi scan into cand[] ----------

int scanCandidates() {
  int n = WiFi.scanNetworks(false, true);
  if (n < 0) n = 0;
  candCount = 0;

  for (int i = 0; i < n && candCount < MAX_CAND; i++) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;

    Candidate &c = cand[candCount++];
    strncpy(c.ssid, ssid.c_str(), 32);
    c.ssid[32] = 0;
    memcpy(c.bssid, WiFi.BSSID(i), 6);
    c.rssi = WiFi.RSSI(i);
    c.channel = WiFi.channel(i);
    c.auth = WiFi.encryptionType(i);
    c.dupSsid = false;
  }
  WiFi.scanDelete();

  for (int i = 0; i < candCount; i++) {
    for (int j = i + 1; j < candCount; j++) {
      if (strcmp(cand[i].ssid, cand[j].ssid) == 0) {
        cand[i].dupSsid = true;
        cand[j].dupSsid = true;
      }
    }
  }

  for (int a = 0; a < candCount - 1; a++) {
    for (int b = 0; b < candCount - 1 - a; b++) {
      if (cand[b].rssi < cand[b + 1].rssi) {
        Candidate tmp = cand[b];
        cand[b] = cand[b + 1];
        cand[b + 1] = tmp;
      }
    }
  }
  return candCount;
}

// ---------- Telegram (stays connected for fast ~2s response) ----------

bool telegramConfigured() {
  return strlen(BOT_TOKEN) > 0 && strcmp(BOT_TOKEN, "YOUR_BOT_TOKEN") != 0 &&
         strlen(HOME_SSID) > 0 && strcmp(HOME_SSID, "YOUR_HOTSPOT_SSID") != 0;
}

bool geminiConfigured() {
  return strlen(GEMINI_API_KEY) > 0 && strcmp(GEMINI_API_KEY, "YOUR_GEMINI_API_KEY") != 0;
}

String unescapeJsonText(const String &s) {
  String out;
  out.reserve(s.length());
  for (unsigned int i = 0; i < s.length(); i++) {
    if (s[i] == '\\' && i + 1 < s.length()) {
      char nxt = s[i + 1];
      if (nxt == 'n') { out += '\n'; i++; continue; }
      if (nxt == 'r') { i++; continue; }
      if (nxt == '"') { out += '"'; i++; continue; }
      if (nxt == '\\') { out += '\\'; i++; continue; }
    }
    out += s[i];
  }
  return out;
}

String analyzeRogueWithGemini(const String &ssid, const String &fakeMac, const String &realMac,
                              int channel, int rssi, const String &note) {
  if (!geminiConfigured() || WiFi.status() != WL_CONNECTED) return "";

  String prompt = "You are a Wi-Fi security assistant. Briefly analyze this Evil Twin alert in under 45 words. "
                  "Give Risk Level (Low/Medium/High) and 1 short reason based on MAC OUI/randomization, signal, and channel. "
                  "SSID: " + ssid + ", Suspicious MAC: " + fakeMac + ", Saved Legit MAC: " + realMac +
                  ", Channel: " + String(channel) + ", Signal: " + String(rssi) + " dBm, Note: " + note;

  String body = "{\"contents\":[{\"parts\":[{\"text\":\"" + jsonEscape(prompt) + "\"}]}],\"generationConfig\":{\"thinkingConfig\":{\"thinkingBudget\":0},\"maxOutputTokens\":120}}";

  const char* models[] = {"gemini-3.8-flash", "gemini-3.6-flash"};
  int httpCode = 0;
  String resp = "";
  for (int m = 0; m < 2; m++) {
    tgClient.stop();  // Free Telegram TLS buffer before opening Gemini TLS
    tgClient.setInsecure();
    HTTPClient http;
    String url = "https://generativelanguage.googleapis.com/v1beta/models/" + String(models[m]) +
                 ":generateContent?key=" + String(GEMINI_API_KEY);
    if (!http.begin(tgClient, url)) { httpCode = -1; continue; }
    http.setTimeout(20000);
    http.addHeader("Content-Type", "application/json");
    httpCode = http.POST(body);
    resp = http.getString();
    http.end();
    tgClient.stop();
    if (httpCode == 200) break;
    if (httpCode != 503 && httpCode != 429 && httpCode >= 0) break;
    delay(800);
  }

  if (httpCode != 200) {
    Serial.println("Gemini HTTP " + String(httpCode) + ": " + resp);
    return "Gemini API error (HTTP " + String(httpCode) + "). Check API key or Wi-Fi.";
  }
  if (resp.length() == 0) return "Gemini returned empty response.";
  int kpos = resp.indexOf("\"text\":");
  if (kpos < 0) return "Gemini parse error (no text field).";
  int q1 = resp.indexOf('"', kpos + 7);
  if (q1 < 0) return "Gemini parse error.";
  int q2 = q1 + 1;
  while (q2 < (int)resp.length()) {
    if (resp[q2] == '"' && resp[q2 - 1] != '\\') break;
    q2++;
  }
  if (q2 <= q1 + 1) return "Gemini parse error.";
  return unescapeJsonText(resp.substring(q1 + 1, q2));
}

void ensureHomeWifiConnected() {
  if (!telegramConfigured()) return;
  if (WiFi.status() == WL_CONNECTED) {
    syncNtpOnce();
    return;
  }
  if (millis() - lastWifiAttemptMs < 10000UL) return;
  lastWifiAttemptMs = millis();

  Serial.println("Connecting to HOME_SSID: " + String(HOME_SSID));
  WiFi.begin(HOME_SSID, HOME_PASS);
}

String jsonEscape(const String &s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"')       out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') {}
    else                out += c;
  }
  return out;
}

String urlEncode(const String &s) {
  String out;
  const char *hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out;
}

bool sendTelegramJson(const String &payload) {
  if (WiFi.status() != WL_CONNECTED) return false;
  String url = "https://api.telegram.org/bot" + String(BOT_TOKEN) + "/sendMessage";
  int code = 0;
  if (tgHttp.begin(tgClient, url)) {
    tgHttp.addHeader("Content-Type", "application/json");
    code = tgHttp.POST(payload);
    tgHttp.end();
  }
  return code == 200;
}

bool sendTelegramText(const String &text) {
  String payload = "{\"chat_id\":\"" + String(CHAT_ID) + "\","
                   "\"text\":\"" + jsonEscape(text) + "\"}";
  return sendTelegramJson(payload);
}

void answerCallback(const String &cbId, const String &toastText) {
  if (cbId.length() == 0 || WiFi.status() != WL_CONNECTED) return;
  String url = "https://api.telegram.org/bot" + String(BOT_TOKEN) +
               "/answerCallbackQuery?callback_query_id=" + urlEncode(cbId) +
               "&text=" + urlEncode(toastText);
  if (tgHttp.begin(tgClient, url)) {
    tgHttp.GET();
    tgHttp.end();
  }
}

void sendMainMenu() {
  String text = "🛡️ Evil Twin Detector Control\n"
                "Saved legit APs: " + String(trustedCount) + "/" + String(MAX_TRUSTED);
  String payload = "{\"chat_id\":\"" + String(CHAT_ID) + "\","
                   "\"text\":\"" + jsonEscape(text) + "\","
                   "\"reply_markup\":{\"inline_keyboard\":["
                   "[{\"text\":\"📡 Learn (Scan Wi-Fi)\",\"callback_data\":\"cmd_learn\"}],"
                   "[{\"text\":\"📋 Saved List / Remove\",\"callback_data\":\"cmd_list\"}],"
                   "[{\"text\":\"📊 Status\",\"callback_data\":\"cmd_status\"},"
                   "{\"text\":\"🗑 Clear All\",\"callback_data\":\"cmd_clear\"}]"
                   "]}}";
  sendTelegramJson(payload);
}

void sendLearnMenu() {
  show("TG: LEARN", "Scanning Wi-Fi...");
  int found = scanCandidates();
  if (found == 0) {
    sendTelegramText("📡 No Wi-Fi networks found.");
    return;
  }

  int showN = found > 8 ? 8 : found;
  String text = "📡 Found " + String(found) + " networks. Check clues before saving:\n\n";
  String kb = "[";

  for (int i = 0; i < showN; i++) {
    Candidate &c = cand[i];
    bool saved = (findTrusted(String(c.ssid), c.bssid) >= 0);
    bool rnd = isRandomMac(c.bssid);
    bool openAuth = (c.auth == WIFI_AUTH_OPEN);

    text += String(i + 1) + ". " + String(c.ssid);
    if (saved)     text += " [SAVED]";
    if (c.dupSsid) text += " ⚠️DUP";
    if (rnd)       text += " ⚠️RND";
    if (openAuth)  text += " ⚠️OPEN";
    text += "\n   MAC: " + macToString(c.bssid) + (rnd ? " (Random/Hotspot)" : " (Factory)") + "\n";
    text += "   " + String(c.rssi) + " dBm | ch " + String(c.channel) + " | " + authName(c.auth) + "\n\n";

    String warn = (c.dupSsid || openAuth) ? " ⚠️" : "";
    String label = String(saved ? "✅ " : "") + String(i + 1) + ". " +
                   String(c.ssid) + " (" + shortMac(c.bssid) + ") " + authName(c.auth) + warn;
    if (i > 0) kb += ",";
    kb += "[{\"text\":\"" + jsonEscape(label) + "\",\"callback_data\":\"pick_" + String(i) + "\"}]";
  }
  kb += ",[{\"text\":\"⬅️ Back to Menu\",\"callback_data\":\"cmd_menu\"}]]";

  String payload = "{\"chat_id\":\"" + String(CHAT_ID) + "\","
                   "\"text\":\"" + jsonEscape(text) + "\","
                   "\"reply_markup\":{\"inline_keyboard\":" + kb + "}}";
  sendTelegramJson(payload);
}

void sendSavedListMenu() {
  if (trustedCount == 0) {
    String payload = "{\"chat_id\":\"" + String(CHAT_ID) + "\","
                     "\"text\":\"📋 No saved Wi-Fi networks yet. Tap Learn to add one.\","
                     "\"reply_markup\":{\"inline_keyboard\":["
                     "[{\"text\":\"📡 Learn (Scan Wi-Fi)\",\"callback_data\":\"cmd_learn\"}]"
                     "]}}";
    sendTelegramJson(payload);
    return;
  }

  int showN = trustedCount > 10 ? 10 : trustedCount;
  String text = "📋 Saved Legit Wi-Fi (" + String(trustedCount) + "/" + String(MAX_TRUSTED) + "):\n"
                "Tap any entry to REMOVE it:";
  String kb = "[";
  for (int i = 0; i < showN; i++) {
    String label = "❌ " + String(i + 1) + ". " + String(trusted[i].ssid) +
                   " (" + shortMac(trusted[i].bssid) + ")";
    if (i > 0) kb += ",";
    kb += "[{\"text\":\"" + jsonEscape(label) + "\",\"callback_data\":\"del_" + String(i) + "\"}]";
  }
  kb += ",[{\"text\":\"🗑 Clear All\",\"callback_data\":\"cmd_clear\"},"
        "{\"text\":\"⬅️ Menu\",\"callback_data\":\"cmd_menu\"}]]";

  String payload = "{\"chat_id\":\"" + String(CHAT_ID) + "\","
                   "\"text\":\"" + jsonEscape(text) + "\","
                   "\"reply_markup\":{\"inline_keyboard\":" + kb + "}}";
  sendTelegramJson(payload);
}

void sendStatusReply() {
  String state = ignoring ? "MUTED (30m)" : (streak >= ALERT_STREAK ? "EVIL TWIN ALERT" : "OK");
  String resetInfo = "Waiting for time sync";
  time_t now = time(nullptr);
  if (savedAtEpoch > 0 && now > 1700000000) {
    int64_t remSec = AUTO_RESET_SEC - ((int64_t)now - savedAtEpoch);
    int remDays = remSec > 0 ? (int)((remSec + 86399) / 86400) : 0;
    resetInfo = String(remDays) + " day(s) left";
  }
  String text = "📊 Detector Status\n"
                "State: " + state + "\n"
                "Saved APs: " + String(trustedCount) + "/" + String(MAX_TRUSTED) + "\n"
                "Auto-reset: " + resetInfo;
  sendTelegramText(text);
}

bool sendTelegramAlert(const String &ssid, const String &fakeMac, const String &realMac,
                       int channel, int rssi, const String &note) {
  if (!telegramConfigured() || WiFi.status() != WL_CONNECTED) return false;

  String text = "🔴 DANGER - Evil Twin Detected\n\n";
  text += "Network: " + ssid + "\n";
  text += "Fake MAC: " + fakeMac + "\n";
  text += "Real MAC: " + realMac + "\n";
  text += "Channel: " + String(channel) + "\n";
  text += "Signal: " + String(rssi) + " dBm\n";
  if (note.length() > 0) text += "Note: " + note + "\n";
  text += "\nWhat to do:\n";
  text += "• Don't connect to this network\n";
  text += "• Use mobile data instead";

  String payload = "{\"chat_id\":\"" + String(CHAT_ID) + "\","
                   "\"text\":\"" + jsonEscape(text) + "\","
                   "\"reply_markup\":{\"inline_keyboard\":[["
                   "{\"text\":\"✅ It's mine\",\"callback_data\":\"mine\"},"
                   "{\"text\":\"⚠️ Real threat\",\"callback_data\":\"threat\"},"
                   "{\"text\":\"🔕 Ignore\",\"callback_data\":\"ignore\"}"
                   "]]}}";
  return sendTelegramJson(payload);
}

String extractJsonString(const String &json, const String &key, int startFrom) {
  int pos = json.indexOf(key, startFrom);
  if (pos < 0) return "";
  pos += key.length();
  int end = json.indexOf('"', pos);
  if (end < 0) return "";
  return json.substring(pos, end);
}

void handleTelegramUpdates() {
  if (!telegramConfigured() || WiFi.status() != WL_CONNECTED) return;

  String url = "https://api.telegram.org/bot" + String(BOT_TOKEN) +
               "/getUpdates?timeout=0&limit=5";
  if (nextUpdateOffset > 0) {
    char buf[24];
    snprintf(buf, sizeof(buf), "%lld", (long long)nextUpdateOffset);
    url += "&offset=" + String(buf);
  }

  String body = "";
  if (tgHttp.begin(tgClient, url)) {
    if (tgHttp.GET() == 200) body = tgHttp.getString();
    tgHttp.end();
  }

  int searchPos = 0;
  while (true) {
    int uidKey = body.indexOf("\"update_id\":", searchPos);
    if (uidKey < 0) break;

    int numStart = uidKey + 12;
    int numEnd = numStart;
    while (numEnd < (int)body.length() && isDigit(body[numEnd])) numEnd++;
    int64_t uid = strtoll(body.substring(numStart, numEnd).c_str(), nullptr, 10);
    if (uid >= nextUpdateOffset) nextUpdateOffset = uid + 1;

    int nextUid = body.indexOf("\"update_id\":", numEnd);
    int chunkEnd = (nextUid < 0) ? body.length() : nextUid;
    String chunk = body.substring(uidKey, chunkEnd);

    if (chunk.indexOf(String(CHAT_ID)) < 0) {
      searchPos = chunkEnd;
      continue;
    }

    int cbPos = chunk.indexOf("\"callback_query\"");
    if (cbPos >= 0) {
      String cbId = extractJsonString(chunk, "\"id\":\"", cbPos);
      String data = extractJsonString(chunk, "\"data\":\"", cbPos);

      if (data == "cmd_menu") {
        answerCallback(cbId, "Menu");
        sendMainMenu();
      } else if (data == "cmd_learn") {
        answerCallback(cbId, "Scanning Wi-Fi...");
        sendLearnMenu();
      } else if (data == "cmd_list") {
        answerCallback(cbId, "Loading saved list...");
        sendSavedListMenu();
      } else if (data == "cmd_status") {
        answerCallback(cbId, "Status");
        sendStatusReply();
      } else if (data == "cmd_clear") {
        answerCallback(cbId, "Cleared all!");
        clearTrusted("Cleared via TG");
        sendTelegramText("🗑 All saved Wi-Fi networks cleared.");
      } else if (data.startsWith("pick_")) {
        int idx = data.substring(5).toInt();
        if (idx >= 0 && idx < candCount) {
          Candidate &c = cand[idx];
          String target = String(c.ssid);
          if (findTrusted(target, c.bssid) >= 0) {
            answerCallback(cbId, "Already saved!");
            sendTelegramText("ℹ️ " + target + " (" + macToString(c.bssid) + ") is already saved.");
          } else if (trustedCount >= MAX_TRUSTED) {
            answerCallback(cbId, "List is full!");
            sendTelegramText("⚠️ List full (max " + String(MAX_TRUSTED) + "). Remove one first.");
          } else {
            Trusted &t = trusted[trustedCount++];
            strncpy(t.ssid, target.c_str(), 32);
            t.ssid[32] = 0;
            memcpy(t.bssid, c.bssid, 6);
            t.auth = c.auth;
            saveTrusted();
            streak = 0;
            answerCallback(cbId, "Saved!");
            sendTelegramText("✅ Saved legit AP:\n" + target + "\nMAC: " + macToString(c.bssid));
            show("SAVED via TG", target.substring(0, 21), macToString(c.bssid));
            beep(150);
          }
        } else {
          answerCallback(cbId, "Scan expired - tap Learn again");
        }
      } else if (data.startsWith("del_")) {
        int idx = data.substring(4).toInt();
        if (idx >= 0 && idx < trustedCount) {
          String remSsid = String(trusted[idx].ssid);
          String remMac = macToString(trusted[idx].bssid);
          removeTrustedAt(idx);
          answerCallback(cbId, "Removed!");
          sendTelegramText("🗑 Removed:\n" + remSsid + "\nMAC: " + remMac);
          show("REMOVED via TG", remSsid.substring(0, 21), remMac);
          beep(150);
          sendSavedListMenu();
        } else {
          answerCallback(cbId, "Already removed");
        }
      } else if (data == "mine") {
        if (hasLastAlert && findTrusted(String(lastAlertSsid), lastAlertBssid) < 0 && trustedCount < MAX_TRUSTED) {
          Trusted &t = trusted[trustedCount++];
          strncpy(t.ssid, lastAlertSsid, 32);
          t.ssid[32] = 0;
          memcpy(t.bssid, lastAlertBssid, 6);
          t.auth = lastAlertAuth;
          saveTrusted();
        }
        streak = 0;
        hasLastAlert = false;
        everSent = false;
        lastSentSsid[0] = 0;
        ignoring = false;
        answerCallback(cbId, "Saved as trusted AP!");
        sendTelegramText("✅ Saved " + String(lastAlertSsid) + " (" +
                         macToString(lastAlertBssid) + ") as trusted.");
        show("TRUSTED via TG", String(lastAlertSsid), macToString(lastAlertBssid));
        beep(100);
      } else if (data == "threat") {
        ignoring = false;
        answerCallback(cbId, "Threat confirmed!");
        sendTelegramText("⚠️ Threat confirmed for " + String(lastAlertSsid) +
                         ". Keep Wi-Fi off and use mobile data.");
        beep(250);
        if (geminiConfigured()) {
          sendTelegramText("⏳ Waiting for Gemini AI analysis...");
          String aiReport = analyzeRogueWithGemini(String(lastAlertSsid), macToString(lastAlertBssid),
                                                   "Saved router", 0, 0, "User confirmed threat");
          if (aiReport.length() > 0) {
            sendTelegramText("🤖 Gemini AI Risk Analysis:\n" + aiReport);
          }
        }
      } else if (data == "ignore") {
        ignoring = true;
        ignoreStartMs = millis();
        hasLastAlert = false;
        answerCallback(cbId, "Muted for 30 minutes");
        sendTelegramText("🔕 Alerts muted for 30 minutes.");
      }
    } else {
      String msgText = extractJsonString(chunk, "\"text\":\"", 0);
      if (msgText == "/start" || msgText == "/menu") {
        sendMainMenu();
      } else if (msgText == "/learn") {
        sendLearnMenu();
      } else if (msgText == "/list") {
        sendSavedListMenu();
      } else if (msgText == "/clear") {
        clearTrusted("Cleared via TG");
        sendTelegramText("🗑 All saved Wi-Fi networks cleared.");
      } else if (msgText == "/status") {
        sendStatusReply();
      }
    }

    searchPos = chunkEnd;
  }
}

// ---------- detection ----------

void doScan() {
  if (ignoring && millis() - ignoreStartMs >= IGNORE_DURATION_MS) {
    ignoring = false;
  }

  int n = WiFi.scanNetworks(false, true);
  if (n < 0) n = 0;

  if (trustedCount == 0) {
    WiFi.scanDelete();
    digitalWrite(PIN_OK, LOW);
    digitalWrite(PIN_ALERT, LOW);
    show("No saved Wi-Fi",
         WiFi.status() == WL_CONNECTED ? "TG: Ready! Send" : "Waiting hotspot",
         WiFi.status() == WL_CONNECTED ? "/menu in Telegram" : String(HOME_SSID),
         "Seen nets: " + String(n));
    return;
  }

  String oledReason = "";
  String badSsid = "";
  String fakeMac = "";
  String realMac = "";
  String tgNote = "";
  uint8_t badBssid[6] = {0};
  uint8_t badAuth = 0;
  int badChannel = 0;
  int badRssi = 0;
  bool alert = false;

  for (int i = 0; i < n; i++) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0 || !isTrustedSsid(ssid)) continue;

    int idx = findTrusted(ssid, WiFi.BSSID(i));
    if (idx < 0) {
      alert = true;
      badSsid = ssid;
      memcpy(badBssid, WiFi.BSSID(i), 6);
      badAuth = WiFi.encryptionType(i);
      fakeMac = macToString(badBssid);
      realMac = getTrustedMacForSsid(ssid);
      badChannel = WiFi.channel(i);
      badRssi = WiFi.RSSI(i);
      oledReason = "New " + String(badRssi) + "dB ch" + String(badChannel);
      break;
    } else if (trusted[idx].auth != WiFi.encryptionType(i)) {
      alert = true;
      badSsid = ssid;
      memcpy(badBssid, WiFi.BSSID(i), 6);
      badAuth = WiFi.encryptionType(i);
      fakeMac = macToString(badBssid);
      realMac = macToString(trusted[idx].bssid);
      badChannel = WiFi.channel(i);
      badRssi = WiFi.RSSI(i);
      oledReason = "Auth type changed";
      tgNote = "Auth changed to " + String(authName(badAuth));
      break;
    }
  }

  if (!alert) {
    for (int i = 0; i < n; i++) {
      String ssid = WiFi.SSID(i);
      if (ssid.length() == 0) continue;
      int lookIdx = findLookalikeTrusted(ssid);
      if (lookIdx >= 0) {
        alert = true;
        badSsid = ssid;
        memcpy(badBssid, WiFi.BSSID(i), 6);
        badAuth = WiFi.encryptionType(i);
        fakeMac = macToString(badBssid);
        realMac = macToString(trusted[lookIdx].bssid);
        badChannel = WiFi.channel(i);
        badRssi = WiFi.RSSI(i);
        oledReason = "Like:" + String(trusted[lookIdx].ssid).substring(0, 16);
        tgNote = "Lookalike SSID mimicking '" + String(trusted[lookIdx].ssid) + "'";
        if (isRandomMac(badBssid)) tgNote += " (Random/Hotspot MAC)";
        break;
      }
    }
  }
  WiFi.scanDelete();

  streak = alert ? streak + 1 : 0;

  if (streak >= ALERT_STREAK && !ignoring) {
    digitalWrite(PIN_OK, LOW);
    digitalWrite(PIN_ALERT, HIGH);
    String name = badSsid.length() > 21 ? badSsid.substring(0, 21) : badSsid;
    show("!! EVIL TWIN? !!", name, oledReason, "Do not connect");
    Serial.println("ALERT: " + badSsid + " Fake=" + fakeMac + " Real=" + realMac);
    beep(300); delay(100); beep(300);

    strncpy(lastAlertSsid, badSsid.c_str(), 32);
    lastAlertSsid[32] = 0;
    memcpy(lastAlertBssid, badBssid, 6);
    lastAlertAuth = badAuth;
    hasLastAlert = true;

    bool isNewThreat = (!everSent || badSsid != String(lastSentSsid) || memcmp(badBssid, lastSentBssid, 6) != 0);
    bool sendReady = (isNewThreat || millis() - lastSent > SEND_COOLDOWN_MS);
    bool retryReady = (isNewThreat || !everTried || millis() - lastTried > RETRY_COOLDOWN_MS);
    if (sendReady && retryReady) {
      everTried = true;
      lastTried = millis();
      if (sendTelegramAlert(badSsid, fakeMac, realMac, badChannel, badRssi, tgNote)) {
        everSent = true;
        lastSent = millis();
        strncpy(lastSentSsid, badSsid.c_str(), 32);
        lastSentSsid[32] = 0;
        memcpy(lastSentBssid, badBssid, 6);
        if (geminiConfigured()) {
          sendTelegramText("⏳ Waiting for Gemini AI analysis...");
          String aiReport = analyzeRogueWithGemini(badSsid, fakeMac, realMac, badChannel, badRssi, tgNote);
          if (aiReport.length() > 0) {
            sendTelegramText("🤖 Gemini AI Risk Analysis:\n" + aiReport);
          }
        }
      }
    }
  } else {
    digitalWrite(PIN_OK, HIGH);
    digitalWrite(PIN_ALERT, LOW);
    show(ignoring ? "Status: MUTED" : "Status: OK",
         "Trusted APs: " + String(trustedCount),
         "Seen nets: " + String(n),
         WiFi.status() == WL_CONNECTED ? "TG: Online" : "TG: Offline");
  }
}

// ---------- main ----------

void setup() {
  Serial.begin(115200);
  pinMode(PIN_OK, OUTPUT);
  pinMode(PIN_ALERT, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);

  Wire.begin(21, 22);
  display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  WiFi.mode(WIFI_STA);
  tgClient.setInsecure();
  tgHttp.setReuse(true);

  loadTrusted();
  Serial.println("Evil Twin Detector started. Trusted APs: " + String(trustedCount));
  show("Evil Twin Detector", "Trusted APs: " + String(trustedCount), "Connecting TG...", HOME_SSID);
  beep(150);

  ensureHomeWifiConnected();
  delay(1500);
  lastScanMs = millis() - SCAN_INTERVAL_MS;
}

void loop() {
  ensureHomeWifiConnected();

  if (millis() - lastResetCheckMs >= 60000UL) {
    lastResetCheckMs = millis();
    checkAutoReset();
  }

  if (millis() - lastScanMs >= SCAN_INTERVAL_MS) {
    lastScanMs = millis();
    doScan();
  }

  if (millis() - lastPollMs >= TG_POLL_INTERVAL_MS) {
    lastPollMs = millis();
    handleTelegramUpdates();
  }

  delay(20);
}
