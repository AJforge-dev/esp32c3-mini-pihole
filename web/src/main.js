import { ESPLoader, Transport } from "esptool-js";
import { serial as polyfillSerial, SerialPolyfillProtocol } from "web-serial-polyfill";

const OFFICIAL_FILES = [
  { url: "/firmware/MiniPiHole_ESP32C3.ino.bootloader.bin", address: 0x0 },
  { url: "/firmware/MiniPiHole_ESP32C3.ino.partitions.bin", address: 0x8000 },
  { url: "/firmware/boot_app0.bin", address: 0xe000 },
  { url: "/firmware/MiniPiHole_ESP32C3.ino.bin", address: 0x10000 },
];

const $ = (id) => document.getElementById(id);

const els = {
  badgeSerial: $("badge-serial"),
  badgeUsb: $("badge-usb"),
  flashForm: $("flash-form"),
  customFields: $("custom-bin-fields"),
  customBinFile: $("custom-bin-file"),
  customOffset: $("custom-offset"),
  flashBaud: $("flash-baud"),
  transportMode: $("transport-mode"),
  eraseAll: $("erase-all"),
  btnFlash: $("btn-flash"),
  flashStatus: $("flash-status"),
  flashProgress: $("flash-progress"),
  terminalLog: $("terminal-log"),
  btnClearLog: $("btn-clear-log"),
  serialConnTag: $("serial-conn-tag"),
  btnSerialConnect: $("btn-serial-connect"),
  btnSerialInfo: $("btn-serial-info"),
  btnSerialDisconnect: $("btn-serial-disconnect"),
  liveDeviceCard: $("live-device-card"),
  devIp: $("dev-ip"),
  devWifi: $("dev-wifi"),
  devCounts: $("dev-counts"),
  devPaused: $("dev-paused"),
  wifiForm: $("wifi-form"),
  wifiSsid: $("wifi-ssid"),
  wifiPass: $("wifi-pass"),
  togglePass: $("toggle-pass"),
  useStatic: $("use-static"),
  staticIpFields: $("static-ip-fields"),
  staticIp: $("static-ip"),
  staticGw: $("static-gw"),
  staticSn: $("static-sn"),
  upstreamDns: $("upstream-dns"),
  btnSaveWifi: $("btn-save-wifi"),
  btnPause: $("btn-pause"),
  btnResume: $("btn-resume"),
  btnReboot: $("btn-reboot"),
  serialCmdForm: $("serial-cmd-form"),
  serialCmdInput: $("serial-cmd-input"),
  btnSendCmd: $("btn-send-cmd"),
  espIp: $("esp-ip"),
  linkEspDash: $("link-esp-dash"),
  linkEspOta: $("link-esp-ota"),
  curlCmd: $("curl-cmd"),
  btnCopyCurl: $("btn-copy-curl"),
};

// Runtime state for live USB CDC Serial connection
let activePort = null;
let serialReader = null;
let serialWriter = null;
let readLoopActive = false;

function log(msg) {
  const ts = new Date().toLocaleTimeString([], { hour12: false });
  els.terminalLog.textContent += `\n[${ts}] ${msg}`;
  els.terminalLog.scrollTop = els.terminalLog.scrollHeight;
}

function setFlashStatus(text, progressPct = null) {
  els.flashStatus.textContent = text;
  if (progressPct !== null) {
    els.flashProgress.value = Math.max(0, Math.min(100, progressPct));
  }
}

function checkCapabilities() {
  const hasSerial = "serial" in navigator;
  const hasUsb = "usb" in navigator;

  els.badgeSerial.textContent = hasSerial ? "Web Serial: Supported" : "Web Serial: Unavailable";
  els.badgeSerial.classList.add(hasSerial ? "pill-ok" : "pill-warn");

  els.badgeUsb.textContent = hasUsb ? "WebUSB OTG: Supported" : "WebUSB OTG: Unavailable";
  els.badgeUsb.classList.add(hasUsb ? "pill-ok" : "pill-warn");
}

function getSerialApi() {
  const mode = els.transportMode.value;
  if (mode === "serial") {
    if (!("serial" in navigator)) throw new Error("Native Web Serial is not supported in this browser. Try WebUSB OTG or Desktop Chrome/Edge.");
    return { api: navigator.serial, isPolyfill: false };
  }
  if (mode === "webusb") {
    if (!("usb" in navigator)) throw new Error("WebUSB is not supported in this browser.");
    return { api: polyfillSerial, isPolyfill: true };
  }
  if ("serial" in navigator) return { api: navigator.serial, isPolyfill: false };
  if ("usb" in navigator) return { api: polyfillSerial, isPolyfill: true };
  throw new Error("Neither Web Serial nor WebUSB is supported in this browser. Use Chrome or Edge.");
}

async function requestEspPort() {
  const { api, isPolyfill } = getSerialApi();
  if (isPolyfill) {
    // WebUSB CDC-ACM polyfill for Android OTG cables
    return await api.requestPort({}, { protocol: SerialPolyfillProtocol.UsbCdcAcm });
  }
  return await api.requestPort();
}

function bufferToBinaryString(arrayBuffer) {
  const bytes = new Uint8Array(arrayBuffer);
  let bin = "";
  const chunk = 0x8000;
  for (let i = 0; i < bytes.length; i += chunk) {
    bin += String.fromCharCode(...bytes.subarray(i, i + chunk));
  }
  return bin;
}

async function fetchBinaryString(url) {
  const res = await fetch(url);
  if (!res.ok) throw new Error(`Failed to download ${url} (${res.status})`);
  return bufferToBinaryString(await res.arrayBuffer());
}

// ---------- Firmware Flasher ----------

els.flashForm.addEventListener("change", () => {
  const mode = els.flashForm.elements.fwSource.value;
  els.customFields.hidden = mode !== "custom";
});

els.flashForm.addEventListener("submit", async (e) => {
  e.preventDefault();
  if (activePort) {
    await disconnectSerial();
  }

  let transport = null;
  els.btnFlash.disabled = true;
  setFlashStatus("Selecting USB port...", 2);

  try {
    const port = await requestEspPort();
    const baudrate = Number(els.flashBaud.value);
    const eraseAll = els.eraseAll.checked;
    const fwSource = els.flashForm.elements.fwSource.value;

    const fileArray = [];
    if (fwSource === "official") {
      setFlashStatus("Downloading Mini Pi-hole v1.2.1 binaries...", 8);
      log("Fetching official ESP32-C3 Mini Pi-hole v1.2.1 binaries...");
      for (const f of OFFICIAL_FILES) {
        const data = await fetchBinaryString(f.url);
        fileArray.push({ data, address: f.address });
        log(`Loaded ${f.url} (${data.length} bytes) @ 0x${f.address.toString(16)}`);
      }
    } else {
      const file = els.customBinFile.files?.[0];
      if (!file) throw new Error("Please select a .bin file to flash.");
      const offset = Number(els.customOffset.value);
      setFlashStatus(`Reading ${file.name}...`, 10);
      const data = bufferToBinaryString(await file.arrayBuffer());
      fileArray.push({ data, address: offset });
      log(`Loaded custom file ${file.name} (${data.length} bytes) @ 0x${offset.toString(16)}`);
    }

    transport = new Transport(port, false);
    const loaderTerminal = {
      clean: () => {},
      writeLine: (txt) => log(txt),
      write: (txt) => {
        if (txt.trim()) log(txt.trim());
      },
    };

    const esploader = new ESPLoader({
      transport,
      baudrate,
      romBaudrate: 115200,
      terminal: loaderTerminal,
    });

    setFlashStatus("Syncing with ESP32-C3 bootloader...", 15);
    const chip = await esploader.main();
    log(`Connected to chip: ${chip}`);

    setFlashStatus("Flashing firmware...", 20);
    await esploader.writeFlash({
      fileArray,
      flashSize: "4MB",
      flashMode: "dio",
      flashFreq: "80m",
      eraseAll,
      compress: true,
      reportProgress: (fileIndex, written, total) => {
        const filePct = total > 0 ? written / total : 0;
        const overall = 20 + ((fileIndex + filePct) / fileArray.length) * 78;
        setFlashStatus(`Flashing part ${fileIndex + 1}/${fileArray.length} (${Math.round(filePct * 100)}%)`, overall);
      },
    });

    setFlashStatus("Resetting ESP32-C3...", 99);
    try {
      await esploader.after("hard_reset", false);
      await transport.setDTR(false);
      await transport.setRTS(true);
      await transport.sleep(120);
      await transport.setRTS(false);
    } catch {}
    setFlashStatus("Flash complete! Tap RST if needed, then connect USB Serial below.", 100);
    log("Flash complete! Device reset. (If Serial shows no reply, tap the RST button on the board once.)");
  } catch (err) {
    const msg = err?.message || String(err);
    setFlashStatus(`Error: ${msg}`, 0);
    log(`ERROR: ${msg}`);
  } finally {
    if (transport) {
      try { await transport.disconnect(); } catch {}
    }
    els.btnFlash.disabled = false;
  }
});

// ---------- USB CDC Serial Provisioner ----------

function updateSerialButtons(connected) {
  els.serialConnTag.textContent = connected ? "Connected (115200)" : "Disconnected";
  els.btnSerialConnect.disabled = connected;
  els.btnSerialDisconnect.disabled = !connected;
  els.btnSerialInfo.disabled = !connected;
  els.btnSaveWifi.disabled = !connected;
  els.btnPause.disabled = !connected;
  els.btnResume.disabled = !connected;
  els.btnReboot.disabled = !connected;
  els.serialCmdInput.disabled = !connected;
  els.btnSendCmd.disabled = !connected;
}

function handleSerialJsonLine(line) {
  if (!line.startsWith("{")) return;
  try {
    const data = JSON.parse(line);
    if (data.type === "info") {
      els.liveDeviceCard.hidden = false;
      els.devIp.textContent = data.ip || "—";
      els.devWifi.textContent = data.apMode ? "Setup AP" : (data.connected ? data.ssid || "Connected" : "Offline");
      els.devCounts.textContent = `${data.total ?? 0} / ${data.blocked ?? 0}`;
      els.devPaused.textContent = data.paused ? "PAUSED" : "ACTIVE";
      if (data.ip && data.ip !== "0.0.0.0") {
        els.espIp.value = data.ip;
        syncOtaLinks();
      }
      if (data.ssid) els.wifiSsid.value = data.ssid;
      if (data.upstreamDns) els.upstreamDns.value = data.upstreamDns;
    }
  } catch {
    // Non-JSON log line
  }
}

async function startSerialReadLoop(port) {
  readLoopActive = true;
  const decoder = new TextDecoder();
  let partial = "";

  try {
    serialReader = port.readable.getReader();
    while (readLoopActive) {
      const { value, done } = await serialReader.read();
      if (done) break;
      if (!value) continue;
      partial += decoder.decode(value, { stream: true });
      const lines = partial.split(/\r?\n/);
      partial = lines.pop() || "";
      for (const ln of lines) {
        if (ln.trim()) {
          log(`[ESP] ${ln}`);
          handleSerialJsonLine(ln.trim());
        }
      }
    }
  } catch (err) {
    if (readLoopActive) log(`Serial read ended: ${err.message || err}`);
  } finally {
    if (serialReader) {
      try { serialReader.releaseLock(); } catch {}
      serialReader = null;
    }
  }
}

async function sendSerialLine(cmd) {
  if (!serialWriter) return;
  const encoder = new TextEncoder();
  await serialWriter.write(encoder.encode(cmd + "\n"));
  log(`> ${cmd}`);
}

async function disconnectSerial() {
  readLoopActive = false;
  try {
    if (serialReader) await serialReader.cancel();
  } catch {}
  try {
    if (serialWriter) serialWriter.releaseLock();
  } catch {}
  serialWriter = null;
  try {
    if (activePort) await activePort.close();
  } catch {}
  activePort = null;
  updateSerialButtons(false);
  log("USB Serial disconnected.");
}

els.btnSerialConnect.addEventListener("click", async () => {
  try {
    const port = await requestEspPort();
    await port.open({ baudRate: 115200 });
    try {
      await port.setSignals({ dataTerminalReady: true, requestToSend: false });
    } catch {}
    activePort = port;
    serialWriter = port.writable.getWriter();
    updateSerialButtons(true);
    log("USB CDC Serial connected at 115200 baud.");
    startSerialReadLoop(port);
    const prevTextLen = els.terminalLog.textContent.length;
    await sendSerialLine("INFO");
    setTimeout(() => {
      if (activePort === port && !els.terminalLog.textContent.slice(prevTextLen).includes("[ESP]")) {
        log("Tip: No [ESP] reply yet. Tap the RST button on the ESP32-C3 once (or make sure you flashed v1.2.0 first).");
      }
    }, 2000);
  } catch (err) {
    log(`Serial connect failed: ${err.message || err}`);
  }
});

els.btnSerialDisconnect.addEventListener("click", disconnectSerial);
els.btnSerialInfo.addEventListener("click", () => sendSerialLine("INFO"));
els.btnPause.addEventListener("click", () => sendSerialLine("PAUSE"));
els.btnResume.addEventListener("click", () => sendSerialLine("RESUME"));
els.btnReboot.addEventListener("click", () => sendSerialLine("REBOOT"));

els.togglePass.addEventListener("click", () => {
  const show = els.wifiPass.type === "password";
  els.wifiPass.type = show ? "text" : "password";
  els.togglePass.setAttribute("aria-pressed", String(show));
  els.togglePass.textContent = show ? "Hide" : "Show";
});

els.useStatic.addEventListener("change", () => {
  els.staticIpFields.hidden = !els.useStatic.checked;
});

els.wifiForm.addEventListener("submit", async (e) => {
  e.preventDefault();
  const ssid = els.wifiSsid.value.trim();
  const pass = els.wifiPass.value;
  const ip = els.useStatic.checked ? els.staticIp.value.trim() : "dhcp";
  const gw = els.staticGw.value.trim() || "192.168.1.1";
  const sn = els.staticSn.value.trim() || "255.255.255.0";
  const dns = els.upstreamDns.value.trim() || "1.1.1.1";

  await sendSerialLine(`SET_WIFI ${ssid}|${pass}|${ip}|${gw}|${sn}|${dns}`);
});

els.serialCmdForm.addEventListener("submit", async (e) => {
  e.preventDefault();
  const cmd = els.serialCmdInput.value.trim();
  if (!cmd) return;
  els.serialCmdInput.value = "";
  await sendSerialLine(cmd);
});

els.btnClearLog.addEventListener("click", () => {
  els.terminalLog.textContent = "Console cleared.";
});

// ---------- OTA Links & Copy ----------

function syncOtaLinks() {
  const ip = els.espIp.value.trim() || "192.168.1.53";
  els.linkEspDash.href = `http://${ip}/`;
  els.linkEspOta.href = `http://${ip}/update`;
  els.curlCmd.textContent = `curl -F "firmware=@MiniPiHole_ESP32C3_v1.2.1.bin" http://${ip}/update`;
}

els.espIp.addEventListener("input", syncOtaLinks);

els.btnCopyCurl.addEventListener("click", async () => {
  try {
    await navigator.clipboard.writeText(els.curlCmd.textContent);
    els.btnCopyCurl.textContent = "Copied!";
    setTimeout(() => { els.btnCopyCurl.textContent = "Copy"; }, 1500);
  } catch {
    els.btnCopyCurl.textContent = "Copy failed";
  }
});

checkCapabilities();
syncOtaLinks();
