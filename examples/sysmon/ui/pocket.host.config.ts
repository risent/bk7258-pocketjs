import { defineHostConfig } from "@pocketjs/framework/host-config";

export default defineHostConfig({
  host: "./pocket.host.json",
  app: {
    id: "dev.bk7258.pocketjs.sysmon",
    title: "BK7258 System Monitor (DEV)",
    version: "0.1.0",
    entry: "main.tsx",
    output: "bk7258-sysmon",
    framework: "solid",
    viewport: { logical: [480, 854], presentation: "native" },
    features: ["text.glyphs.baked"],
  },
});
