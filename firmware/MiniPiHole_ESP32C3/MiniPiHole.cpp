#include "MiniPiHole.h"

// ===================== DEFAULTS =====================
// Optional hardcoded fallback; leave empty to configure via USB Serial,
// Web Flasher, or Setup AP ("MiniPiHole-Setup" at 192.168.4.1).
static const char* DEFAULT_WIFI_SSID = "";
static const char* DEFAULT_WIFI_PASS = "";

static const char* DEFAULT_UPSTREAM_DNS = "1.1.1.1";
static const char* SETUP_AP_SSID = "MiniPiHole-Setup";
static const uint32_t PAUSE_MS = 5UL * 60UL * 1000UL;  // 5 minutes

// Starter blocklist (domain + all subdomains)
static const char* BLOCKLIST[] = {
  "doubleclick.net",
  "googlesyndication.com",
  "googleadservices.com",
  "adservice.google.com",
  "pagead2.googlesyndication.com",
  "google-analytics.com",
  "googletagmanager.com",
  "googletagservices.com",
  "adnxs.com",
  "taboola.com",
  "outbrain.com",
  "criteo.com",
  "criteo.net",
  "rubiconproject.com",
  "pubmatic.com",
  "openx.net",
  "scorecardresearch.com",
  "quantserve.com",
  "adsrvr.org",
  "moatads.com",
  "amazon-adsystem.com",
  "ads.yahoo.com",
  "advertising.com",
  "facebook.net",
  "hotjar.com",
  "mixpanel.com",
  "app-measurement.com",
  "unityads.unity3d.com",
  "ads.mopub.com",
  "applovin.com",
  "inmobi.com",
  "adcolony.com",
  "vungle.com",
  "chartboost.com",
  "ads.tiktok.com",
  "analytics.tiktok.com",
  "ads.twitter.com",
  "static.ads-twitter.com",
};
static const size_t BLOCKLIST_SIZE = sizeof(BLOCKLIST) / sizeof(BLOCKLIST[0]);

// ===================== NETWORK & STATE =====================
#define DNS_PORT        53
#define UPSTREAM_LPORT  5353
#define MAX_PKT         1232
#define MAX_PENDING     24
#define LOG_SIZE        25
#define PENDING_TIMEOUT 5000
#define MAX_CUSTOM_DOMAINS 32

static WiFiUDP dnsServer;
static WiFiUDP upstreamSock;
static WebServer web(80);
static Preferences prefs;

struct Pending {
  bool used;
  uint16_t newId;
  uint16_t origId;
  IPAddress ip;
  uint16_t port;
  uint32_t ts;
};
static Pending pending[MAX_PENDING];

struct LogEntry {
  char domain[64];
  bool blocked;
};
static LogEntry logRing[LOG_SIZE];
static int logPos = 0;

static uint8_t buf[MAX_PKT];
static uint16_t nextId = 1;

static uint32_t totalQueries = 0;
static uint32_t blockedQueries = 0;
static uint32_t forwardedQueries = 0;
static uint32_t pausedUntil = 0;
static bool pauseActive = false;

// Runtime config loaded from NVS
static String cfgSsid;
static String cfgPass;
static bool cfgUseStatic = false;
static IPAddress cfgLocalIP(192, 168, 1, 53);
static IPAddress cfgGateway(192, 168, 1, 1);
static IPAddress cfgSubnet(255, 255, 255, 0);
static IPAddress cfgUpstreamDNS(1, 1, 1, 1);

static String customBlock[MAX_CUSTOM_DOMAINS];
static size_t customBlockCount = 0;

static bool apModeActive = false;
static bool otaUploadOk = false;
static String otaError = "";
static String serialLineBuf = "";

// ===================== HELPERS =====================

static bool isPaused() {
  if (pauseActive && (int32_t)(millis() - pausedUntil) >= 0) pauseActive = false;
  return pauseActive;
}

static String normalizeDomain(String d) {
  d.trim();
  d.toLowerCase();
  while (d.startsWith(".")) d.remove(0, 1);
  while (d.endsWith(".")) d.remove(d.length() - 1);
  return d;
}

static bool matchDomain(const String& domain, const String& entry) {
  if (entry.length() == 0) return false;
  if (domain == entry) return true;
  if (domain.length() > entry.length() + 1 && domain.endsWith("." + entry)) return true;
  return false;
}

static bool isBlocked(const String& domain) {
  for (size_t i = 0; i < customBlockCount; i++) {
    if (matchDomain(domain, customBlock[i])) return true;
  }
  for (size_t i = 0; i < BLOCKLIST_SIZE; i++) {
    if (matchDomain(domain, String(BLOCKLIST[i]))) return true;
  }
  return false;
}

static int parseQuestion(const uint8_t* p, int len, String& name, uint16_t& qtype) {
  int pos = 12;
  name = "";
  while (pos < len) {
    uint8_t l = p[pos++];
    if (l == 0) break;
    if (l & 0xC0) return -1;
    if (pos + l > len) return -1;
    if (name.length()) name += '.';
    for (int i = 0; i < l; i++) name += (char)tolower(p[pos + i]);
    pos += l;
  }
  if (pos + 4 > len) return -1;
  qtype = (p[pos] << 8) | p[pos + 1];
  return pos + 4;
}

static void addLog(const String& d, bool blocked) {
  strncpy(logRing[logPos].domain, d.c_str(), sizeof(logRing[logPos].domain) - 1);
  logRing[logPos].domain[sizeof(logRing[logPos].domain) - 1] = 0;
  logRing[logPos].blocked = blocked;
  logPos = (logPos + 1) % LOG_SIZE;
}

static String uptimeStr() {
  uint32_t s = millis() / 1000;
  char t[32];
  snprintf(t, sizeof(t), "%ud %02uh %02um %02us", s / 86400, (s / 3600) % 24, (s / 60) % 60, s % 60);
  return String(t);
}

static String htmlEscape(const String& in) {
  String out;
  out.reserve(in.length());
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (c == '&') out += F("&amp;");
    else if (c == '<') out += F("&lt;");
    else if (c == '>') out += F("&gt;");
    else if (c == '"') out += F("&quot;");
    else out += c;
  }
  return out;
}

static String jsonEscape(const String& in) {
  String out;
  out.reserve(in.length());
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c == '\n') out += F("\\n");
    else if (c == '\r') out += F("\\r");
    else out += c;
  }
  return out;
}

// ===================== NVS STORAGE =====================

static void parseCustomBlockList(const String& raw) {
  customBlockCount = 0;
  int start = 0;
  while (start < (int)raw.length() && customBlockCount < MAX_CUSTOM_DOMAINS) {
    int nl = raw.indexOf('\n', start);
    if (nl < 0) nl = raw.length();
    String item = normalizeDomain(raw.substring(start, nl));
    if (item.length() > 0) {
      customBlock[customBlockCount++] = item;
    }
    start = nl + 1;
  }
}

static void saveCustomBlockList() {
  String joined;
  for (size_t i = 0; i < customBlockCount; i++) {
    if (i > 0) joined += '\n';
    joined += customBlock[i];
  }
  prefs.begin("pihole", false);
  prefs.putString("cblock", joined);
  prefs.end();
}

static void loadConfig() {
  prefs.begin("pihole", true);
  cfgSsid = prefs.getString("ssid", DEFAULT_WIFI_SSID);
  cfgPass = prefs.getString("pass", DEFAULT_WIFI_PASS);
  cfgUseStatic = prefs.getBool("static", false);
  String ipStr = prefs.getString("ip", "192.168.1.53");
  String gwStr = prefs.getString("gw", "192.168.1.1");
  String snStr = prefs.getString("sn", "255.255.255.0");
  String dnsStr = prefs.getString("dns", DEFAULT_UPSTREAM_DNS);
  String rawBlock = prefs.getString("cblock", "");
  prefs.end();

  cfgLocalIP.fromString(ipStr);
  cfgGateway.fromString(gwStr);
  cfgSubnet.fromString(snStr);
  cfgUpstreamDNS.fromString(dnsStr);
  parseCustomBlockList(rawBlock);
}

static void saveWiFiConfig(const String& ssid, const String& pass, bool useStatic,
                           const String& ip, const String& gw, const String& sn,
                           const String& upDns) {
  prefs.begin("pihole", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putBool("static", useStatic);
  if (ip.length()) prefs.putString("ip", ip);
  if (gw.length()) prefs.putString("gw", gw);
  if (sn.length()) prefs.putString("sn", sn);
  if (upDns.length()) prefs.putString("dns", upDns);
  prefs.end();
  loadConfig();
}

// ===================== DNS HANDLING =====================

static void replyWithIP(IPAddress ip, uint16_t port, int qEnd, uint16_t qtype, IPAddress ansIp) {
  buf[2] = 0x81;
  buf[3] = 0x80;
  buf[6] = 0;
  buf[7] = (qtype == 1) ? 1 : 0;
  buf[8] = buf[9] = buf[10] = buf[11] = 0;
  int len = qEnd;

  if (qtype == 1) {
    const uint8_t ans[] = {
      0xC0, 0x0C,
      0x00, 0x01,
      0x00, 0x01,
      0x00, 0x00, 0x00, 0x3C,
      0x00, 0x04,
      ansIp[0], ansIp[1], ansIp[2], ansIp[3]
    };
    memcpy(buf + len, ans, sizeof(ans));
    len += sizeof(ans);
  }

  dnsServer.beginPacket(ip, port);
  dnsServer.write(buf, len);
  dnsServer.endPacket();
}

static void forwardToUpstream(IPAddress ip, uint16_t port, int len) {
  int slot = -1;
  uint32_t now = millis();
  for (int i = 0; i < MAX_PENDING; i++) {
    if (!pending[i].used || now - pending[i].ts > PENDING_TIMEOUT) {
      slot = i;
      break;
    }
  }
  if (slot < 0) return;

  uint16_t origId = (buf[0] << 8) | buf[1];
  uint16_t newId = nextId++;
  if (nextId == 0) nextId = 1;

  pending[slot] = { true, newId, origId, ip, port, now };
  buf[0] = newId >> 8;
  buf[1] = newId & 0xFF;

  upstreamSock.beginPacket(cfgUpstreamDNS, 53);
  upstreamSock.write(buf, len);
  upstreamSock.endPacket();
  forwardedQueries++;
}

static void handleClientPacket() {
  int len = dnsServer.parsePacket();
  if (len <= 12 || len > MAX_PKT) {
    if (len > 0) dnsServer.flush();
    return;
  }
  IPAddress cip = dnsServer.remoteIP();
  uint16_t cport = dnsServer.remotePort();
  dnsServer.read(buf, len);

  if (buf[2] & 0x80) return;
  if (((buf[2] >> 3) & 0x0F) != 0) {
    if (!apModeActive) forwardToUpstream(cip, cport, len);
    return;
  }

  String name;
  uint16_t qtype;
  int qEnd = parseQuestion(buf, len, name, qtype);
  if (qEnd < 0) {
    if (!apModeActive) forwardToUpstream(cip, cport, len);
    return;
  }

  if (apModeActive) {
    replyWithIP(cip, cport, qEnd, qtype, WiFi.softAPIP());
    return;
  }

  totalQueries++;
  bool block = !isPaused() && isBlocked(name);
  addLog(name, block);

  if (block) {
    blockedQueries++;
    replyWithIP(cip, cport, qEnd, qtype, IPAddress(0, 0, 0, 0));
  } else {
    forwardToUpstream(cip, cport, len);
  }
}

static void handleUpstreamPacket() {
  int len = upstreamSock.parsePacket();
  if (len < 12 || len > MAX_PKT) {
    if (len > 0) upstreamSock.flush();
    return;
  }
  upstreamSock.read(buf, len);
  uint16_t id = (buf[0] << 8) | buf[1];

  for (int i = 0; i < MAX_PENDING; i++) {
    if (pending[i].used && pending[i].newId == id) {
      buf[0] = pending[i].origId >> 8;
      buf[1] = pending[i].origId & 0xFF;
      dnsServer.beginPacket(pending[i].ip, pending[i].port);
      dnsServer.write(buf, len);
      dnsServer.endPacket();
      pending[i].used = false;
      return;
    }
  }
}

// ===================== WIFI & SETUP AP =====================

static void startSetupAP() {
  apModeActive = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP(SETUP_AP_SSID);
  IPAddress apIP = WiFi.softAPIP();
  dnsServer.stop();
  dnsServer.begin(DNS_PORT);
  Serial.print(F("[AP] Setup portal active: SSID="));
  Serial.print(SETUP_AP_SSID);
  Serial.print(F(" IP="));
  Serial.println(apIP);
}

static bool connectWiFi() {
  if (cfgSsid.length() == 0) {
    Serial.println(F("[WiFi] No SSID configured."));
    return false;
  }

  apModeActive = false;
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);

  if (cfgUseStatic) {
    WiFi.config(cfgLocalIP, cfgGateway, cfgSubnet, cfgUpstreamDNS);
  } else {
    WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
  }

  WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
  WiFi.setTxPower(WIFI_POWER_8_5dBm);  // C3 SuperMini stability fix

  Serial.print(F("[WiFi] Connecting to "));
  Serial.print(cfgSsid);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 15000) {
    delay(300);
    Serial.print('.');
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print(F("[WiFi] Connected! DNS IP: "));
    Serial.println(WiFi.localIP());
    return true;
  }

  Serial.println(F("[WiFi] Connection failed."));
  return false;
}

// ===================== WEB DASHBOARD & OTA =====================

static void sendCorsHeaders() {
  web.sendHeader(F("Access-Control-Allow-Origin"), F("*"));
  web.sendHeader(F("Access-Control-Allow-Methods"), F("GET, POST, OPTIONS"));
  web.sendHeader(F("Access-Control-Allow-Headers"), F("Content-Type"));
}

static void handleOptions() {
  sendCorsHeaders();
  web.send(204);
}

static void handleApiStatus() {
  sendCorsHeaders();
  String json = "{";
  json += "\"version\":\"" + String(FW_VERSION) + "\",";
  json += "\"mode\":\"" + String(apModeActive ? "setup_ap" : "dns_blocker") + "\",";
  json += "\"connected\":" + String(WiFi.status() == WL_CONNECTED ? "true" : "false") + ",";
  json += "\"ssid\":\"" + jsonEscape(cfgSsid) + "\",";
  json += "\"ip\":\"" + (apModeActive ? WiFi.softAPIP().toString() : WiFi.localIP().toString()) + "\",";
  json += "\"upstreamDns\":\"" + cfgUpstreamDNS.toString() + "\",";
  json += "\"totalQueries\":" + String(totalQueries) + ",";
  json += "\"blockedQueries\":" + String(blockedQueries) + ",";
  json += "\"forwardedQueries\":" + String(forwardedQueries) + ",";
  json += "\"paused\":" + String(isPaused() ? "true" : "false") + ",";
  json += "\"uptimeSec\":" + String(millis() / 1000) + ",";
  json += "\"heapKB\":" + String(ESP.getFreeHeap() / 1024) + ",";
  json += "\"rssi\":" + String(WiFi.RSSI()) + ",";
  json += "\"blocklistCount\":" + String(BLOCKLIST_SIZE + customBlockCount);
  json += "}";
  web.send(200, F("application/json"), json);
}

static void handleSetupPage() {
  String h;
  h.reserve(3200);
  h += F("<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<title>Mini Pi-hole Setup & OTA</title>"
         "<style>body{font-family:system-ui,sans-serif;background:#0d1117;color:#e6edf3;"
         "margin:auto;padding:18px;max-width:520px}"
         "h1{font-size:20px;margin-bottom:4px}.sub{color:#8b949e;font-size:13px;margin-bottom:16px}"
         ".card{background:#161b22;border:1px solid #30363d;border-radius:12px;padding:16px;margin-bottom:14px}"
         "label{display:block;font-size:13px;color:#8b949e;margin-top:10px}"
         "input{width:100%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #30363d;"
         "background:#0d1117;color:#e6edf3;margin-top:4px;font-size:15px}"
         "button{margin-top:14px;width:100%;padding:11px;border:0;border-radius:8px;background:#2f81f7;"
         "color:#fff;font-weight:600;font-size:15px;cursor:pointer}"
         "a{color:#58a6ff;text-decoration:none;font-size:14px}</style></head><body>");
  h += F("<h1>ESP32-C3 Mini Pi-hole</h1><div class='sub'>Wi-Fi &amp; DNS Configuration</div>");
  h += F("<div class='card'><form method='POST' action='/savewifi'>");
  h += "<label>Wi-Fi SSID</label><input name='ssid' value='" + htmlEscape(cfgSsid) + "' required>";
  h += "<label>Wi-Fi Password</label><input name='pass' type='password' value='" + htmlEscape(cfgPass) + "'>";
  h += "<label><input style='width:auto' type='checkbox' name='static' value='1' " + String(cfgUseStatic ? "checked" : "") + "> Use Static IP (recommended for DNS)</label>";
  h += "<label>Static IP</label><input name='ip' value='" + cfgLocalIP.toString() + "'>";
  h += "<label>Router Gateway</label><input name='gw' value='" + cfgGateway.toString() + "'>";
  h += "<label>Subnet Mask</label><input name='sn' value='" + cfgSubnet.toString() + "'>";
  h += "<label>Upstream DNS</label><input name='dns' value='" + cfgUpstreamDNS.toString() + "'>";
  h += F("<button type='submit'>Save &amp; Connect</button></form></div>");
  h += F("<p><a href='/'>&larr; Dashboard</a> &middot; <a href='/update'>OTA Firmware Update</a></p></body></html>");
  web.send(200, F("text/html"), h);
}

static void handleSaveWifi() {
  String ssid = web.arg("ssid");
  String pass = web.arg("pass");
  bool useStatic = web.hasArg("static");
  String ip = web.arg("ip");
  String gw = web.arg("gw");
  String sn = web.arg("sn");
  String dns = web.arg("dns");
  saveWiFiConfig(ssid, pass, useStatic, ip, gw, sn, dns);

  web.send(200, F("text/html"),
           F("<html><body style='font-family:sans-serif;background:#0d1117;color:#e6edf3;padding:24px'>"
             "<h2>Saved!</h2><p>Rebooting ESP32-C3 to connect to your Wi-Fi...</p></body></html>"));
  delay(600);
  ESP.restart();
}

static void handleUpdatePage() {
  String h;
  h.reserve(2000);
  h += F("<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<title>OTA Firmware Update</title>"
         "<style>body{font-family:system-ui,sans-serif;background:#0d1117;color:#e6edf3;"
         "margin:auto;padding:18px;max-width:520px}"
         ".card{background:#161b22;border:1px solid #30363d;border-radius:12px;padding:18px}"
         "input[type=file]{margin:12px 0;color:#8b949e}"
         "button{padding:11px 18px;border:0;border-radius:8px;background:#238636;color:#fff;"
         "font-weight:600;cursor:pointer}a{color:#58a6ff;font-size:14px}</style></head><body>"
         "<h1>OTA Firmware Update</h1>"
         "<div class='card'><p>Current firmware: <strong>v" FW_VERSION "</strong></p>"
         "<form method='POST' action='/update' enctype='multipart/form-data'>"
         "<input type='file' name='firmware' accept='.bin' required><br>"
         "<button type='submit'>Upload &amp; Flash OTA</button></form></div>"
         "<p><a href='/'>&larr; Back to Dashboard</a></p></body></html>");
  web.send(200, F("text/html"), h);
}

static void handleUpdateDone() {
  sendCorsHeaders();
  if (otaUploadOk && !Update.hasError()) {
    web.send(200, F("text/html"),
             F("<html><body style='font-family:sans-serif;background:#0d1117;color:#4cd38b;padding:24px'>"
               "<h2>OTA Update Successful!</h2><p>Rebooting ESP32-C3... <a href='/' style='color:#58a6ff'>Return</a></p></body></html>"));
    delay(600);
    ESP.restart();
  } else {
    web.send(500, F("text/plain"), "OTA Failed: " + otaError);
  }
}

static void handleUpdateUpload() {
  HTTPUpload& upload = web.upload();
  if (upload.status == UPLOAD_FILE_START) {
    otaUploadOk = false;
    otaError = "";
    Serial.printf("[OTA] Start: %s\n", upload.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
      otaError = Update.errorString();
      Update.printError(Serial);
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
      otaError = Update.errorString();
      Update.printError(Serial);
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (Update.end(true)) {
      otaUploadOk = true;
      Serial.printf("[OTA] Success: %u bytes\n", upload.totalSize);
    } else {
      otaError = Update.errorString();
      Update.printError(Serial);
    }
  }
}

static void handleAddBlock() {
  if (web.hasArg("domain")) {
    String d = normalizeDomain(web.arg("domain"));
    if (d.length() > 0 && customBlockCount < MAX_CUSTOM_DOMAINS) {
      bool exists = false;
      for (size_t i = 0; i < customBlockCount; i++) {
        if (customBlock[i] == d) exists = true;
      }
      if (!exists) {
        customBlock[customBlockCount++] = d;
        saveCustomBlockList();
      }
    }
  }
  web.sendHeader(F("Location"), F("/"));
  web.send(302);
}

static void handleRoot() {
  if (apModeActive) {
    handleSetupPage();
    return;
  }

  float pct = totalQueries ? (100.0f * blockedQueries / totalQueries) : 0;
  String h;
  h.reserve(4500);
  h += F("<!DOCTYPE html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<meta http-equiv='refresh' content='5'><title>ESP32-C3 Mini Pi-hole</title>"
         "<style>body{font-family:system-ui,sans-serif;background:#10151c;color:#e6edf3;"
         "margin:auto;padding:16px;max-width:680px}"
         "h1{font-size:20px;margin:0 0 12px}.grid{display:grid;grid-template-columns:repeat(2,1fr);gap:10px}"
         ".card{background:#1a222d;border-radius:10px;padding:14px}"
         ".big{font-size:26px;font-weight:700}.small{color:#8b98a5;font-size:12px}"
         ".b{color:#ff6b6b}.a{color:#4cd38b}"
         "a.btn,button{display:inline-block;margin:10px 8px 0 0;padding:9px 14px;border-radius:8px;"
         "background:#2f81f7;color:#fff;text-decoration:none;border:0;font-size:14px;cursor:pointer}"
         "a.sec{background:#30363d}"
         "input{padding:8px 10px;border-radius:8px;border:1px solid #30363d;background:#0d1117;color:#fff}"
         "li{font-size:13px;padding:3px 0;list-style:none;word-break:break-all;border-bottom:1px solid #1f2937}"
         "ul{padding:0}</style></head><body>");
  h += "<h1>ESP32-C3 Mini Pi-hole <span class='small'>v" FW_VERSION "</span></h1>";
  h += "<div class='grid'>";
  h += "<div class='card'><div class='small'>Total queries</div><div class='big'>" + String(totalQueries) + "</div></div>";
  h += "<div class='card'><div class='small'>Blocked</div><div class='big b'>" + String(blockedQueries) + "</div></div>";
  h += "<div class='card'><div class='small'>Blocked %</div><div class='big'>" + String(pct, 1) + "%</div></div>";
  h += "<div class='card'><div class='small'>Status</div><div class='big " + String(isPaused() ? "b'>PAUSED" : "a'>ACTIVE") + "</div></div>";
  h += "<div class='card'><div class='small'>Uptime</div><div>" + uptimeStr() + "</div></div>";
  h += "<div class='card'><div class='small'>Heap / RSSI / IP</div><div>" + String(ESP.getFreeHeap() / 1024) + " KB / " + String(WiFi.RSSI()) + " dBm / " + WiFi.localIP().toString() + "</div></div>";
  h += "</div>";

  h += "<p><a class='btn' href='/pause'>Pause 5 min</a>"
       "<a class='btn' href='/resume'>Resume</a>"
       "<a class='btn sec' href='/setup'>Wi-Fi Setup</a>"
       "<a class='btn sec' href='/update'>OTA Update</a></p>";

  h += "<form method='POST' action='/block' style='margin-top:14px'>"
       "<input name='domain' placeholder='ads.example.com' required> "
       "<button type='submit'>+ Block Domain</button></form>";

  h += "<h3>Recent queries</h3><ul>";
  for (int i = 1; i <= LOG_SIZE; i++) {
    int idx = (logPos - i + LOG_SIZE) % LOG_SIZE;
    if (!logRing[idx].domain[0]) continue;
    h += String("<li class='") + (logRing[idx].blocked ? "b'>&#10005; " : "a'>&#10003; ") + htmlEscape(logRing[idx].domain) + "</li>";
  }
  h += "</ul><p class='small'>Blocklist: " + String(BLOCKLIST_SIZE) + " built-in + " + String(customBlockCount) + " custom &middot; Upstream DNS: " + cfgUpstreamDNS.toString() + "</p>";
  h += "</body></html>";
  web.send(200, F("text/html"), h);
}

static void handlePause() {
  pauseActive = true;
  pausedUntil = millis() + PAUSE_MS;
  web.sendHeader(F("Location"), F("/"));
  web.send(302);
}

static void handleResume() {
  pauseActive = false;
  web.sendHeader(F("Location"), F("/"));
  web.send(302);
}

// ===================== USB CDC SERIAL PROVISIONING =====================

static void printSerialInfo() {
  Serial.print(F("{\"type\":\"info\",\"version\":\""));
  Serial.print(FW_VERSION);
  Serial.print(F("\",\"ssid\":\""));
  Serial.print(jsonEscape(cfgSsid));
  Serial.print(F("\",\"connected\":"));
  Serial.print(WiFi.status() == WL_CONNECTED ? F("true") : F("false"));
  Serial.print(F(",\"apMode\":"));
  Serial.print(apModeActive ? F("true") : F("false"));
  Serial.print(F(",\"ip\":\""));
  Serial.print(apModeActive ? WiFi.softAPIP().toString() : WiFi.localIP().toString());
  Serial.print(F("\",\"upstreamDns\":\""));
  Serial.print(cfgUpstreamDNS.toString());
  Serial.print(F("\",\"total\":"));
  Serial.print(totalQueries);
  Serial.print(F(",\"blocked\":"));
  Serial.print(blockedQueries);
  Serial.print(F(",\"paused\":"));
  Serial.print(isPaused() ? F("true") : F("false"));
  Serial.print(F(",\"heapKB\":"));
  Serial.print(ESP.getFreeHeap() / 1024);
  Serial.print(F(",\"rssi\":"));
  Serial.print(WiFi.RSSI());
  Serial.println(F("}"));
}

static String getField(const String& s, int idx, char sep = '|') {
  int start = 0;
  for (int i = 0; i < idx; i++) {
    int p = s.indexOf(sep, start);
    if (p < 0) return "";
    start = p + 1;
  }
  int end = s.indexOf(sep, start);
  return (end < 0) ? s.substring(start) : s.substring(start, end);
}

static void processSerialCommand(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;

  if (cmd == "PING") {
    Serial.println(F("{\"type\":\"pong\"}"));
  } else if (cmd == "INFO") {
    printSerialInfo();
  } else if (cmd == "PAUSE") {
    pauseActive = true;
    pausedUntil = millis() + PAUSE_MS;
    Serial.println(F("{\"type\":\"ok\",\"msg\":\"Paused 5 min\"}"));
  } else if (cmd == "RESUME") {
    pauseActive = false;
    Serial.println(F("{\"type\":\"ok\",\"msg\":\"Resumed\"}"));
  } else if (cmd.startsWith("ADD_BLOCK ")) {
    String d = normalizeDomain(cmd.substring(10));
    if (d.length() > 0 && customBlockCount < MAX_CUSTOM_DOMAINS) {
      customBlock[customBlockCount++] = d;
      saveCustomBlockList();
      Serial.println("{\"type\":\"ok\",\"msg\":\"Blocked " + jsonEscape(d) + "\"}");
    } else {
      Serial.println(F("{\"type\":\"err\",\"msg\":\"Invalid or full custom list\"}"));
    }
  } else if (cmd.startsWith("SET_WIFI ")) {
    String payload = cmd.substring(9);
    String ssid = getField(payload, 0);
    String pass = getField(payload, 1);
    String ip = getField(payload, 2);
    String gw = getField(payload, 3);
    String sn = getField(payload, 4);
    String dns = getField(payload, 5);
    bool useStatic = (ip.length() > 0 && ip != "dhcp");
    if (!useStatic) ip = "192.168.1.53";
    if (gw.length() == 0) gw = "192.168.1.1";
    if (sn.length() == 0) sn = "255.255.255.0";
    if (dns.length() == 0) dns = "1.1.1.1";

    saveWiFiConfig(ssid, pass, useStatic, ip, gw, sn, dns);
    Serial.println(F("{\"type\":\"ok\",\"msg\":\"WiFi config saved. Reconnecting...\"}"));
    if (connectWiFi()) {
      dnsServer.begin(DNS_PORT);
      upstreamSock.begin(UPSTREAM_LPORT);
      printSerialInfo();
    } else {
      startSetupAP();
      printSerialInfo();
    }
  } else if (cmd == "RESET_CFG") {
    prefs.begin("pihole", false);
    prefs.clear();
    prefs.end();
    loadConfig();
    Serial.println(F("{\"type\":\"ok\",\"msg\":\"Config cleared\"}"));
  } else if (cmd == "REBOOT") {
    Serial.println(F("{\"type\":\"ok\",\"msg\":\"Rebooting...\"}"));
    delay(200);
    ESP.restart();
  } else {
    Serial.println(F("{\"type\":\"err\",\"msg\":\"Unknown command\"}"));
  }
}

static void pollSerial() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n') {
      processSerialCommand(serialLineBuf);
      serialLineBuf = "";
    } else if (c != '\r' && serialLineBuf.length() < 256) {
      serialLineBuf += c;
    }
  }
}

// ===================== ENTRYPOINTS =====================

void miniPiHoleSetup() {
  Serial.begin(115200);
  delay(800);
  memset(pending, 0, sizeof(pending));
  memset(logRing, 0, sizeof(logRing));

  loadConfig();
  Serial.println(F("\n=== ESP32-C3 Mini Pi-hole v" FW_VERSION " ==="));

  if (connectWiFi()) {
    dnsServer.begin(DNS_PORT);
    upstreamSock.begin(UPSTREAM_LPORT);
    Serial.println(F("[DNS] Ready. Set your router DNS to this IP."));
  } else {
    startSetupAP();
  }

  web.on("/", HTTP_GET, handleRoot);
  web.on("/setup", HTTP_GET, handleSetupPage);
  web.on("/savewifi", HTTP_POST, handleSaveWifi);
  web.on("/pause", HTTP_GET, handlePause);
  web.on("/resume", HTTP_GET, handleResume);
  web.on("/block", HTTP_POST, handleAddBlock);
  web.on("/api/status", HTTP_GET, handleApiStatus);
  web.on("/api/status", HTTP_OPTIONS, handleOptions);
  web.on("/update", HTTP_GET, handleUpdatePage);
  web.on("/update", HTTP_OPTIONS, handleOptions);
  web.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  web.onNotFound(handleRoot);
  web.begin();
}

void miniPiHoleLoop() {
  pollSerial();

  if (apModeActive) {
    handleClientPacket();
    web.handleClient();
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    static uint32_t lastTry = 0;
    if (millis() - lastTry > 10000) {
      lastTry = millis();
      Serial.println(F("[WiFi] Reconnecting..."));
      WiFi.disconnect();
      WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
    }
    web.handleClient();
    delay(20);
    return;
  }

  handleClientPacket();
  handleUpstreamPacket();
  web.handleClient();
}
