import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { defineConfig } from "vite";
const proxy = { "/api": "http://127.0.0.1:8080" };
const pin =
  process.env.JKC_CLOSING_ENABLED === "1"
    ? (process.env.JKC_CLOSING_SHA256 || "").toLowerCase()
    : "";
if (process.env.JKC_CLOSING_ENABLED === "1" && !/^[a-f0-9]{64}$/.test(pin))
  throw Error("启用收盘后备需要经审核的 SHA-256 摘要");
const projectIssues = "https://github.com/Misty-Bridge/jinkuaicha/issues";
export function feedbackLink(value: string = projectIssues) {
  if (!value) return "公开反馈渠道尚未开放。";
  const u = new URL(value);
  if (
    u.protocol !== "https:" ||
    u.username ||
    u.password ||
    u.search ||
    u.hash ||
    !/^([a-z0-9-]+\.)+[a-z]{2,}$/.test(u.hostname) ||
    (/(^|\.)(localhost|local|internal|github\.com)$/.test(u.hostname) &&
      u.href !== projectIssues) ||
    u.port
  )
    throw Error("请配置经核验的公开 HTTPS 反馈地址，不能含账号、参数或片段");
  return (
    '<a rel="noreferrer noopener" target="_blank" href="' +
    u.href.replaceAll("&", "&amp;").replaceAll('"', "&quot;") +
    '">打开公开反馈渠道</a>。'
  );
}
const feedback = feedbackLink(process.env.JKC_PUBLIC_FEEDBACK_URL?.trim());
export default defineConfig(({ command, mode }) => {
  const publicMarket =
    command === "build" &&
    mode === "production" &&
    process.env.JKC_PUBLIC_MARKET === "1";
  return {
    plugins: [
      {
        name: "public-market-csp",
        apply: "build",
        transformIndexHtml(html) {
          if (!publicMarket) return html;
          const original = "connect-src 'self';";
          if (html.split(original).length !== 2)
            throw Error("公开行情连接策略定位失败");
          return html.replace(
            original,
            "connect-src 'self' https://api.jinkuaicha.com;",
          );
        },
      },
      {
        name: "public-feedback",
        apply: "build",
        writeBundle(opts) {
          if (!opts.dir) return;
          for (const name of ["privacy", "agreement"]) {
            const path = join(opts.dir, "pages", name + ".html"),
              text = readFileSync(
                publicMarket
                  ? new URL("./market-pages/" + name + ".html", import.meta.url)
                  : path,
                "utf8",
              );
            const slot = /<!--feedback-->[\s\S]*?<!--\/feedback-->/;
            if (!slot.test(text)) throw Error("反馈入口定位失败");
            writeFileSync(
              path,
              text.replace(slot, () => feedback),
            );
          }
        },
      },
    ],
    define: {
      __CLOSING_PIN__: JSON.stringify(pin),
      __PUBLIC_MARKET__: publicMarket,
    },
    envDir: false,
    worker: { rollupOptions: { output: { entryFileNames: "sw.js" } } },
    server: { proxy },
    preview: { proxy },
  };
});
