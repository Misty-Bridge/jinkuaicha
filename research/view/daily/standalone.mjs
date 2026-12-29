import path from "node:path";
import { readFile, writeFile, readdir } from "node:fs/promises";
import assert from "node:assert/strict";
const root = path.resolve(process.argv[2]),
  dir = path.join(root, "assets");
const files = await readdir(dir);
assert.equal(files.length, 2);
const js = await readFile(
  path.join(
    dir,
    files.find((x) => x.endsWith(".js")),
  ),
  "utf8",
);
const css = await readFile(
  path.join(
    dir,
    files.find((x) => x.endsWith(".css")),
  ),
  "utf8",
);
assert(
  !js.includes("</script") &&
    !css.includes("</style") &&
    js.includes("所有基金与报价均为合成案例"),
);
const html = `<!doctype html><html lang="zh-CN"><head><meta charset="UTF-8"><meta name="viewport" content="width=device-width,initial-scale=1"><meta http-equiv="Content-Security-Policy" content="default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'none'; base-uri 'none'; form-action 'none'"><title>持仓风格与估值 · 合成研究演示 · 金快查</title><style>${css}</style></head><body><div id="root"></div><script>${js}</script></body></html>`;
await writeFile(path.resolve(process.argv[3]), html);
