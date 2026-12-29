import { build } from "vite";
import { readFile, readdir } from "node:fs/promises";
import path from "node:path";
import assert from "node:assert/strict";
const data = JSON.parse(await readFile(path.resolve(process.argv[2]), "utf8"));
assert(
  data.scope === "paper" &&
    data.rights === "paper_only" &&
    data.schema === "style.c5.v1" &&
    data.strategy === "strict-z2.v1",
);
assert(
  data.funds.length === 12 &&
    data.funds.every(
      (v, i) => v.code === String(940000 + i) && v.name.startsWith("模拟"),
    ),
);
const root = path.resolve("daily/demo");
await build({
  root,
  base: "/style/",
  publicDir: false,
  logLevel: "error",
  define: { __PAPER_CASES__: JSON.stringify(data) },
  build: { modulePreload: false, sourcemap: false },
});
const files = (
  await readdir(path.join(root, "dist"), {
    recursive: true,
    withFileTypes: true,
  })
).filter((x) => x.isFile());
assert.equal(files.length, 3);
for (const file of files) {
  const bytes = await readFile(path.join(file.parentPath, file.name), "utf8");
  assert(
    !/\/style\/api|localhost|127\.0\.0\.1|https?:\/\/(?:api\.|www\.(?!w3\.org\/))|GET \/|\.sourceMappingURL|SECRET|\.env\b|file:\/\/|[A-Za-z]:\\\\|\/mnt\/d\/|\/var\/tmp\/|fetch\(/i.test(
      bytes,
    ),
    file.name,
  );
}
console.log("Static paper assets OK", files.map((f) => f.name).join(" "));
