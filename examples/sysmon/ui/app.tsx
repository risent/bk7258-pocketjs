// BK7258 System Monitor + Live Camera Preview (PocketJS + SolidJS on CPU2)
// Non-release diagnostic UI rendered on ST7701SN 480x854 RGB565 panel.
// Reads live FreeRTOS / Armino SDK / V2 firmware metrics from globalThis.__bk7258Sysmon.read().
// CPU2 composites live 320x240 RGB565 camera video (from CPU1 DVP tap) at (x=24, y=96).

import { createSignal } from "solid-js";
import { Text, View } from "@pocketjs/framework/components";
import { onFrame } from "@pocketjs/framework/lifecycle";

export interface SysmonTelemetry {
  uptimeMs: number;
  cpu0SramTotal: number;
  cpu0SramFree: number;
  cpu0SramMinFree: number;
  cpu1SramTotal: number;
  cpu1SramFree: number;
  cpu1SramMinFree: number;
  psramTotal: number;
  psramFree: number;
  psramMinFree: number;
  cpu0PsramTotal: number;
  cpu0PsramFree: number;
  cpu0Tasks: number;
  cpu1Tasks: number;
  wifiConnected: boolean;
  wifiRssi: number;
  wifiChannel: number;
  wifiSsid: string;
  ipAddr: string;
  fps: number;
  renderUs: number;
  frameCount: number;
  qjsHeapUsed: number;
  ipcSeq: number;
  boardName: string;
  mqttConnected: boolean;
  mqttTls: boolean;
  mqttInflight: number;
  mqttPubSent: number;
  mqttFail: number;
  bleAdv: boolean;
  bleLocked: boolean;
  recActive: boolean;
  camUp: boolean;
  camState: number;
  camFps: number;
  camFrames: number;
  rtmpConnected: boolean;
  rtmpSentFrames: number;
  rtmpSentBytes: number;
  rtmpKbps: number;
  rtmpLostBytes: number;
  rtmpRingUsed: number;
  motionActive: boolean;
  motionEpisodes: number;
  motionFrames: number;
}

declare global {
  var __bk7258Sysmon: { read(): SysmonTelemetry } | undefined;
}

const HISTORY_LEN = 16;
const HIST_SLOTS = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15];
const BAR_TRACK_W = 432;

function fallbackTelemetry(tick: number): SysmonTelemetry {
  const wave = Math.sin(tick * 0.25);
  return {
    uptimeMs: tick * 100,
    cpu0SramTotal: 206088,
    cpu0SramFree: Math.round(100000 + wave * 8000),
    cpu0SramMinFree: 87000,
    cpu1SramTotal: 65536,
    cpu1SramFree: Math.round(44800 - wave * 2000),
    cpu1SramMinFree: 40500,
    psramTotal: 5111808,
    psramFree: Math.round(1580000 + wave * 32000),
    psramMinFree: 1480000,
    cpu0PsramTotal: 524288,
    cpu0PsramFree: 279552,
    cpu0Tasks: 31,
    cpu1Tasks: 6,
    wifiConnected: true,
    wifiRssi: -39 + Math.round(wave * 2),
    wifiChannel: 6,
    wifiSsid: "BK7258-LAB",
    ipAddr: "192.0.2.20",
    fps: 1,
    renderUs: 880000,
    frameCount: tick,
    qjsHeapUsed: 1120 * 1024,
    ipcSeq: Math.floor(tick / 2),
    boardName: "BK7258 CPU2 (ST7701SN)",
    mqttConnected: true,
    mqttTls: true,
    mqttInflight: 0,
    mqttPubSent: 12,
    mqttFail: 0,
    bleAdv: false,
    bleLocked: true,
    recActive: false,
    camUp: true,
    camState: 1,
    camFps: 15,
    camFrames: tick * 3,
    rtmpConnected: false,
    rtmpSentFrames: 0,
    rtmpSentBytes: 0,
    rtmpKbps: 0,
    rtmpLostBytes: 0,
    rtmpRingUsed: 0,
    motionActive: false,
    motionEpisodes: 2,
    motionFrames: tick * 5,
  };
}

function readTelemetry(tick: number): SysmonTelemetry {
  const bridge = globalThis.__bk7258Sysmon;
  if (bridge && typeof bridge.read === "function") {
    return bridge.read();
  }
  return fallbackTelemetry(tick);
}

function fmtKB(bytes: number): string {
  const kb = Math.max(0, Math.round(bytes / 1024));
  return kb + "K";
}

function fmtUptime(ms: number): string {
  const totalSec = Math.max(0, Math.floor(ms / 1000));
  const h = Math.floor(totalSec / 3600);
  const m = Math.floor((totalSec % 3600) / 60);
  const s = totalSec % 60;
  const pad = (n: number) => (n < 10 ? "0" + n : String(n));
  return pad(h) + ":" + pad(m) + ":" + pad(s);
}

function usedPct(total: number, free: number): number {
  if (total <= 0) return 0;
  const used = Math.max(0, total - free);
  return Math.min(100, Math.max(0, Math.round((used * 100) / total)));
}

function barFillClass(pct: number): string {
  if (pct >= 85) return "h-2 rounded-sm bg-rose-500";
  if (pct >= 70) return "h-2 rounded-sm bg-amber-400";
  return "h-2 rounded-sm bg-emerald-400";
}

function pctTextClass(pct: number): string {
  if (pct >= 85) return "text-xs font-bold text-rose-400";
  if (pct >= 70) return "text-xs font-bold text-amber-300";
  return "text-xs font-bold text-emerald-400";
}

function CompactMemBar(props: {
  title: string;
  total: number;
  free: number;
  minFree: number;
  extra?: string;
}) {
  const pct = () => usedPct(props.total, props.free);
  const used = () => Math.max(0, props.total - props.free);
  const fillW = () => Math.max(4, Math.round((BAR_TRACK_W * pct()) / 100));

  return (
    <View class="flex flex-col gap-1">
      <View class="flex flex-row items-center justify-between">
        <Text class="text-xs font-bold text-slate-200">{props.title}</Text>
        <View class="flex flex-row items-center gap-2">
          <Text class="text-xs text-slate-400">
            {fmtKB(used())}/{fmtKB(props.total)}  FREE {fmtKB(props.free)}  MIN {fmtKB(props.minFree)}
            {props.extra ? "  " + props.extra : ""}
          </Text>
          <Text class={pctTextClass(pct())}>{pct()}%</Text>
        </View>
      </View>
      <View class="w-[432px] h-2 rounded-sm bg-slate-800 overflow-hidden">
        <View class={barFillClass(pct())} style={{ width: fillW() }} />
      </View>
    </View>
  );
}

export default function App() {
  const [tick, setTick] = createSignal(0);
  const [tel, setTel] = createSignal<SysmonTelemetry>(readTelemetry(0));
  const [sramHist, setSramHist] = createSignal<number[]>(new Array(HISTORY_LEN).fill(0));
  const [psramHist, setPsramHist] = createSignal<number[]>(new Array(HISTORY_LEN).fill(0));

  onFrame(() => {
    const nextTick = tick() + 1;
    setTick(nextTick);
    const sample = readTelemetry(nextTick);
    setTel(sample);
    setSramHist((prev) => [...prev.slice(1), usedPct(sample.cpu0SramTotal, sample.cpu0SramFree)]);
    setPsramHist((prev) => [...prev.slice(1), usedPct(sample.psramTotal, sample.psramFree)]);
  });

  const heartbeatOn = () => (tick() & 1) === 0;
  const renderMsText = () => {
    const us = tel().renderUs;
    if (us <= 0) return "--";
    return Math.round(us / 1000) + "ms";
  };

  return (
    <View class="w-[480px] h-[854px] bg-slate-950 p-[12px] flex flex-col gap-[8px]">
      {/* Header (y=12..58) */}
      <View class="h-[46px] flex flex-row items-center justify-between bg-slate-900 border border-slate-800 rounded-md px-3">
        <View class="flex flex-row items-center gap-2">
          <View class={heartbeatOn() ? "w-2 h-2 rounded-sm bg-emerald-400" : "w-2 h-2 rounded-sm bg-slate-600"} />
          <Text class="text-base font-bold text-white">BK7258 SYSMON</Text>
          <View class="bg-amber-950 border border-amber-600 rounded-sm px-1.5 py-0.5">
            <Text class="text-xs font-bold text-amber-300">CPU2 LIVE</Text>
          </View>
        </View>
        <Text class="text-xs font-bold text-cyan-300">UP {fmtUptime(tel().uptimeMs)}</Text>
      </View>

      {/* Live Camera Preview Card (y=66..344; 320x240 video blit at x=24, y=96) */}
      <View class="h-[278px] bg-slate-900 border border-slate-800 rounded-md px-[12px] py-[8px] flex flex-col gap-[2px]">
        <View class="h-[20px] flex flex-row items-center justify-between">
          <View class="flex flex-row items-center gap-2">
            <Text class="text-xs font-bold text-slate-300">LIVE CAMERA</Text>
            <View class={tel().camFrames > 0 ? "bg-emerald-950 border border-emerald-600 rounded-sm px-1.5" : "bg-slate-800 border border-slate-700 rounded-sm px-1.5"}>
              <Text class={tel().camFrames > 0 ? "text-xs font-bold text-emerald-300" : "text-xs font-bold text-slate-400"}>
                {tel().camFrames > 0 ? "DVP " + tel().camFps + " FPS" : (tel().camUp ? "OPENING" : "STANDBY")}
              </Text>
            </View>
          </View>
          <View class="flex flex-row items-center gap-2">
            <View class={tel().motionActive ? "bg-amber-950 border border-amber-500 rounded-sm px-1.5" : "bg-slate-800 border border-slate-700 rounded-sm px-1.5"}>
              <Text class={tel().motionActive ? "text-xs font-bold text-amber-300" : "text-xs text-slate-400"}>
                {tel().motionActive ? "MOTION!" : "MOT " + tel().motionEpisodes}
              </Text>
            </View>
            <Text class="text-xs text-slate-400">640x480 H264</Text>
          </View>
        </View>

        <View class="flex flex-row gap-[8px] h-[240px]">
          {/* Exact 320x240 viewport at (x=24, y=96) where CPU2 blits live RGB565 video */}
          <View class="w-[320px] h-[240px] bg-black border border-slate-700 flex flex-col items-center justify-center">
            <Text class="text-sm font-bold text-slate-500">
              {tel().camFrames > 0 ? "" : "WAITING FOR CAMERA..."}
            </Text>
          </View>

          {/* Right sidebar: live video / RTMP / edge stats */}
          <View class="w-[104px] h-[240px] bg-slate-950 border border-slate-800 rounded-sm p-2 flex flex-col justify-between">
            <View class="flex flex-col">
              <Text class="text-xs text-slate-500">RTMP PUSH</Text>
              <Text class={tel().rtmpConnected ? "text-sm font-bold text-emerald-400" : "text-sm font-bold text-slate-400"}>
                {tel().rtmpConnected ? "LIVE" : "IDLE"}
              </Text>
            </View>
            <View class="flex flex-col">
              <Text class="text-xs text-slate-500">BITRATE</Text>
              <Text class="text-sm font-bold text-cyan-300">{tel().rtmpKbps} kbps</Text>
            </View>
            <View class="flex flex-col">
              <Text class="text-xs text-slate-500">SENT / LOST</Text>
              <Text class="text-xs font-bold text-white">{tel().rtmpSentFrames}f / {fmtKB(tel().rtmpLostBytes)}</Text>
            </View>
            <View class="flex flex-col">
              <Text class="text-xs text-slate-500">RING BUF</Text>
              <Text class="text-xs font-bold text-sky-300">{fmtKB(tel().rtmpRingUsed)}</Text>
            </View>
            <View class="flex flex-col">
              <Text class="text-xs text-slate-500">CAM FRAMES</Text>
              <Text class="text-xs font-bold text-emerald-300">{tel().camFrames}</Text>
            </View>
            <View class="flex flex-col">
              <Text class="text-xs text-slate-500">SD REC</Text>
              <Text class={tel().recActive ? "text-xs font-bold text-rose-400" : "text-xs font-bold text-slate-400"}>
                {tel().recActive ? "RECORDING" : "IDLE"}
              </Text>
            </View>
          </View>
        </View>
      </View>

      {/* Memory Section */}
      <View class="bg-slate-900 border border-slate-800 rounded-md px-3 py-2 flex flex-col gap-2">
        <CompactMemBar
          title="CPU0 SRAM"
          total={tel().cpu0SramTotal}
          free={tel().cpu0SramFree}
          minFree={tel().cpu0SramMinFree}
        />
        <CompactMemBar
          title="CPU2 SRAM"
          total={tel().cpu1SramTotal}
          free={tel().cpu1SramFree}
          minFree={tel().cpu1SramMinFree}
        />
        <CompactMemBar
          title="CPU2 PSRAM"
          total={tel().psramTotal}
          free={tel().psramFree}
          minFree={tel().psramMinFree}
          extra={"C0:" + fmtKB(tel().cpu0PsramFree)}
        />
      </View>

      {/* Trend Sparkline */}
      <View class="bg-slate-900 border border-slate-800 rounded-md px-3 py-2 flex flex-col gap-1">
        <View class="flex flex-row items-center justify-between">
          <Text class="text-xs font-bold text-slate-300">MEMORY TREND (16 SAMPLES)</Text>
          <View class="flex flex-row items-center gap-3">
            <View class="flex flex-row items-center gap-1">
              <View class="w-2 h-2 bg-cyan-400" />
              <Text class="text-xs text-slate-400">C0 SRAM</Text>
            </View>
            <View class="flex flex-row items-center gap-1">
              <View class="w-2 h-2 bg-violet-400" />
              <Text class="text-xs text-slate-400">C2 PSRAM</Text>
            </View>
          </View>
        </View>
        <View class="flex flex-row items-end justify-between h-[42px] bg-slate-950 rounded-sm px-2 py-1 border border-slate-800">
          {HIST_SLOTS.map((idx) => {
            const sH = () => Math.max(2, Math.round(((sramHist()[idx] ?? 0) * 32) / 100));
            const pH = () => Math.max(2, Math.round(((psramHist()[idx] ?? 0) * 32) / 100));
            return (
              <View class="flex flex-row items-end gap-0.5 h-[32px]">
                <View class="w-2 bg-cyan-400" style={{ height: sH() }} />
                <View class="w-2 bg-violet-400" style={{ height: pH() }} />
              </View>
            );
          })}
        </View>
      </View>

      {/* Wi-Fi & V2 Cloud (MQTT5 mTLS + BLE) */}
      <View class="flex flex-row gap-[8px]">
        <View class="flex-1 bg-slate-900 border border-slate-800 rounded-md p-2.5 flex flex-col gap-1">
          <View class="flex flex-row items-center justify-between">
            <Text class="text-xs font-bold text-slate-300">WI-FI</Text>
            <Text class={tel().wifiConnected ? "text-xs font-bold text-emerald-400" : "text-xs font-bold text-rose-400"}>
              {tel().wifiConnected ? tel().wifiRssi + " dBm" : "OFFLINE"}
            </Text>
          </View>
          <Text class="text-xs font-bold text-white">{tel().wifiSsid}</Text>
          <Text class="text-xs text-cyan-300">{tel().ipAddr}  CH {tel().wifiChannel}</Text>
        </View>

        <View class="flex-1 bg-slate-900 border border-slate-800 rounded-md p-2.5 flex flex-col gap-1">
          <View class="flex flex-row items-center justify-between">
            <Text class="text-xs font-bold text-slate-300">V2 MQTT5</Text>
            <Text class={tel().mqttConnected ? "text-xs font-bold text-emerald-400" : "text-xs font-bold text-amber-400"}>
              {tel().mqttConnected ? "ONLINE" : (tel().mqttTls ? "TLS UP" : "CONN...")}
            </Text>
          </View>
          <Text class="text-xs font-bold text-white">PUB {tel().mqttPubSent}  FAIL {tel().mqttFail}</Text>
          <Text class="text-xs text-slate-400">
            INFLIGHT {tel().mqttInflight}  BLE {tel().bleLocked ? "LOCK" : (tel().bleAdv ? "ADV" : "OFF")}
          </Text>
        </View>
      </View>

      {/* RTOS & PocketJS Runtime Footer */}
      <View class="bg-slate-900 border border-slate-800 rounded-md px-3 py-2 flex flex-row items-center justify-between">
        <View class="flex flex-col">
          <Text class="text-xs text-slate-400">TASKS C0/C2</Text>
          <Text class="text-sm font-bold text-white">{tel().cpu0Tasks} / {tel().cpu1Tasks}</Text>
        </View>
        <View class="flex flex-col">
          <Text class="text-xs text-slate-400">UI FPS</Text>
          <Text class="text-sm font-bold text-emerald-400">{tel().fps} fps</Text>
        </View>
        <View class="flex flex-col">
          <Text class="text-xs text-slate-400">RENDER</Text>
          <Text class="text-sm font-bold text-cyan-300">{renderMsText()}</Text>
        </View>
        <View class="flex flex-col">
          <Text class="text-xs text-slate-400">QJS HEAP</Text>
          <Text class="text-sm font-bold text-amber-300">{fmtKB(tel().qjsHeapUsed)}</Text>
        </View>
        <View class="flex flex-col">
          <Text class="text-xs text-slate-400">IPC / F</Text>
          <Text class="text-sm font-bold text-slate-200">#{tel().ipcSeq}/{tel().frameCount}</Text>
        </View>
      </View>
    </View>
  );
}
