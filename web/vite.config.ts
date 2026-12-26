import { defineConfig } from "vite";
const proxy = { "/api": "http://127.0.0.1:8080" };
export default defineConfig({
  envDir: false,
  worker: { rollupOptions: { output: { entryFileNames: "sw.js" } } },
  server: { proxy },
  preview: { proxy },
});
