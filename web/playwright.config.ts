import { defineConfig } from "@playwright/test";
const port = Number(process.env.JKC_TEST_PORT ?? 5271);
if (!Number.isInteger(port) || port < 1024 || port > 65535)
  throw Error("invalid test port");
const baseURL = "http://127.0.0.1:" + port;
export default defineConfig({
  testDir: "tests",
  workers: 2,
  timeout: 60000,
  use: {
    channel: "chrome",
    baseURL,
    trace: "off",
    serviceWorkers: "block",
    screenshot: "off",
  },
  projects: [
    { name: "desktop", use: { viewport: { width: 1440, height: 900 } } },
    {
      name: "phone",
      use: {
        viewport: { width: 375, height: 812 },
        isMobile: true,
        hasTouch: true,
      },
    },
  ],
  webServer: {
    command:
      "npm run preview -- --host 127.0.0.1 --port " + port + " --strictPort",
    url: baseURL,
    timeout: 60000,
  },
});
