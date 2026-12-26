// Node 24. Only copy reviewed paths. Never read local configuration or follow links.
import { createHash } from "node:crypto";
import { dirname, posix, resolve, relative, sep, isAbsolute } from "node:path";
import {
  existsSync,
  readdirSync,
  lstatSync,
  mkdirSync,
  readFileSync,
  writeFileSync,
  realpathSync,
} from "node:fs";

// Retain reusable procedures, never a deployment diary or machine inventory.
function publicText(path: string, source: string) {
  let text = source;
  if (path === "ops/README.md" && /^## .*主机现状$/m.test(text)) {
    text = text
      .replace(/^[\s\S]*?(?=^## 隔离预迁与正式切流)/m, "# 身份服务发布与恢复模板\n\n所有操作仅供独立测试环境参考，实际部署需单独授权。\n\n")
      .replace(/^## .*主机现状\n[\s\S]*?(?=^## )/m, "");
  }
  if (path === "ops/rc4-review.md") {
    text = text
      .replace(/^此文记录审查要求。.*$/m, "仅供隔离环境评估，不能据此推断任何实际部署状态。")
      .replace(/^现有应用仍有.*?。/m, "")
      .replace(/旧库未见.*?。/g, "缺少来源或报告日时禁止宣称估值有效。")
      .replace(/当前 rc3 .*?。/g, "先在受限单元内完成进程转储保护自检。");
  }
  if (path === "ops/rc4-acceptance.md") {
    text = text
      .replace(/^# .*rc4 身份验收实例$/m, "# rc4 合成验收示例")
      .replace(/^## 已安装的版本$/m, "## 示例版本")
      .replace(/^- .*?SHA-256 .*$/m, "- 以下路径和版本仅供演示。将各组件摘要占位符替换为独立可信构建清单中的 SHA-256，否则检查将失败。")
      .replace(/^(test .*?sha256sum < (jkc-server|jkc-smoke).*? = )[a-f0-9]{64}$/gm, '$1"REPLACE_WITH_TRUSTED_SHA256"');
  }
  if (path === "ops/rc4-origin.md")
    text = text.replace(/^本次使用本机 .*$/m, "语法通过不能证明运行时路由正确。");
  if (path === "crates/market/README.md")
    text = text
      .replace(/^## 只读核对（供 .*$/m, "## 隔离环境只读核对")
      .replace(/^## .* PG14 与本地模型的差异\n[\s\S]*?(?=^## |(?![\s\S]))/m, "## 兼容旧版数据库\n\n仅在隔离库验证列权限、交易日和持仓报告日。未确认报告日时不使用映射日期代替。\n\n");
  if (/(?:\b(?:ecs-|i-)[a-z0-9]{15,}\b|\b(?:10\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])|192\.168)\.\d{1,3}\.\d{1,3}\b|(?<!\/proc\/"\$pid)(?:^|[\s"'])\/root\/[^\s/]+\/)/m.test(text) ||
      (path.endsWith(".md") && /主机现状|预迁已完成|已完成隔离预迁|旧库已核实|已安装的版本/.test(text)))
    throw Error("Review deployment context " + path);
  return text;
}

const root = realpathSync(resolve(import.meta.dirname, "../../.."));
const arg = process.argv[2];
if (!arg || process.argv.length !== 3)
  throw Error("Usage: node crates/server/tools/export.ts NEW_DIRECTORY");
const out = resolve(arg);
const parent = realpathSync(dirname(out));
const within = relative(root, parent);
if (
  existsSync(out) ||
  !(isAbsolute(within) || within === ".." || within.startsWith(".." + sep))
)
  throw Error("Destination must be a new directory outside the source tree");
const manifest = "crates/server/tools/files.txt";
const files = readFileSync(resolve(root, manifest), "utf8")
  .trim()
  .split(/\r?\n/);
const pending = new Map<string, Buffer>();
const decoder = new TextDecoder("utf-8", { fatal: true });
for (const file of files) {
  if (
    file !== "web/functions/api/[[path]].ts" &&
    !/^(?:Cargo\.(?:toml|lock)|LICENSE|(?:crates\/(?:server|market|identity|ingest|formula|operations)|contracts|web|qa|ops)\/[A-Za-z0-9_./-]+)$/.test(
      file,
    )
  )
    throw Error("Invalid path in manifest");
  let src = root;
  for (const part of file.split("/")) {
    if (
      !part ||
      part === ".." ||
      part === "." ||
      (part.startsWith(".") && part !== ".gitignore") ||
      /^(node_modules|target|dist|coverage|cache|test-results)$/i.test(part)
    )
      throw Error("Disallowed path");
    src = resolve(src, part);
    if (lstatSync(src).isSymbolicLink()) throw Error("Link rejected " + file);
  }
  const info = lstatSync(src);
  if (!info.isFile() || info.size > 4_194_304 || info.nlink !== 1)
    throw Error("Unsafe file " + file);
  let bytes = readFileSync(src);
  if (["web/public/brand.png", "web/public/brand-512.png"].includes(file)) {
    if (bytes.subarray(0, 8).toString("hex") !== "89504e470d0a1a0a")
      throw Error("Invalid brand asset");
  } else {
    let body: string;
    try {
      body = decoder.decode(bytes);
    } catch {
      console.error("Invalid UTF-8: " + file);
      process.exit(1);
    }
    if (
      /\x00|(?:[A-Z]:[\\/]+Users[\\/]|(?<![\w./-])\/(?:Users|home)\/[^/\r\n]+\/)|-----BEGIN (?:\w+ )?PRIVATE KEY-----|(?:github_pat_|gh[pousr]_)[A-Za-z0-9_]{25,}|(?:postgres(?:ql)?|https?):\/\/[^\s/@:]+:[^\s/@]+@|AKIA[A-Z0-9]{16}|LTAI[A-Za-z0-9]{16,}/i.test(
        body,
      )
    )
      throw Error("Review content " + file);
    const lf = publicText(file, body.replace(/\r\n?/g, "\n"))
      .replace(/^[ \t]+$/gm, "")
      .replace(/[ \t\n]+$/u, "");
    if (/[ \t]+\n/.test(lf)) throw Error("Review trailing spaces " + file);
    bytes = Buffer.from(lf ? lf + "\n" : "");
  }
  if (pending.has(file)) throw Error("Duplicate " + file);
  pending.set(file, bytes);
}
// Never auto-include an unreviewed source. Report missing references before writing anything.
const missing = new Set<string>();
function inspect(dir: string) {
  for (const entry of readdirSync(resolve(root, dir), {
    withFileTypes: true,
  })) {
    const name = entry.name;
    if (name.startsWith(".") || entry.isSymbolicLink()) continue;
    const path = dir + "/" + name;
    if (entry.isDirectory()) {
      if (
        ![
          "target",
          "dist",
          "node_modules",
          "legacy-only",
          "test-results",
          "coverage",
          "playwright-report",
          "cache",
        ].includes(name)
      )
        inspect(path);
    } else if (
      entry.isFile() &&
      /\.(?:rs|toml|lock|sql|ts|mts|mjs|tsx|css|html|webmanifest|service|conf|md|sh|ps1|json|ya?ml|png|svg)$/i.test(
        name,
      ) &&
      !pending.has(path)
    ) {
      missing.add(path);
    }
  }
}
for (const dir of ["crates", "contracts", "web", "qa", "ops"]) inspect(dir);
for (const [name, bytes] of pending) {
  if (!name.endsWith(".rs")) continue;
  const body = bytes.toString();
  const dir = posix.dirname(name);
  for (const [, target] of body.matchAll(
    /(?:include(?:_str|_bytes)?!\s*\(\s*|#\[path\s*=\s*)"([^"]+)"/g,
  )) {
    const path = posix.join(dir, target);
    if (!pending.has(path)) missing.add(path);
  }
  const withoutOverrides = body.replace(
    /#\[path\s*=\s*"[^"]+"\]\s*(?:pub\s+)?mod\s+\w+\s*;/g,
    "",
  );
  for (const [, mod] of withoutOverrides.matchAll(
    /^\s*(?:pub(?:\([^)]*\))?\s+)?mod\s+(\w+)\s*;/gm,
  )) {
    const base =
      /\/(lib|main|mod)\.rs$/.test(name) ||
      /\/(?:bin|tests|examples)\//.test(name)
        ? dir
        : name.slice(0, -3);
    if (
      !pending.has(base + "/" + mod + ".rs") &&
      !pending.has(base + "/" + mod + "/mod.rs")
    )
      missing.add(base + "/" + mod + ".rs");
  }
}
const qaFixture = pending.get("qa/local.ts")!.toString();
for (const file of pending.keys()) {
  if (
    file.startsWith("crates/identity/migrations/") &&
    file.endsWith(".sql") &&
    !qaFixture.includes(file)
  )
    missing.add("qa/local.ts -> " + file);
}
if (missing.size) {
  for (const path of missing) console.error("Review manifest entry: " + path);
  process.exit(1);
}
for (const dir of ["web", "qa", "crates/identity/cloud"]) {
  const pkg = JSON.parse(pending.get(dir + "/package.json")!.toString());
  const lock = JSON.parse(pending.get(dir + "/package-lock.json")!.toString());
  for (const kind of ["dependencies", "devDependencies"]) {
    const fields = (obj: Record<string, string>) =>
      JSON.stringify(Object.entries(obj ?? {}).sort());
    if (fields(pkg[kind]) !== fields(lock.packages[""][kind]))
      throw Error("Stale npm lock " + dir);
  }
  for (const [name, meta] of Object.entries<any>(lock.packages)) {
    if (
      name &&
      (!meta.resolved?.startsWith("https://registry.npmjs.org/") ||
        !meta.integrity)
    )
      throw Error("Incomplete npm lock " + dir);
  }
}
pending.set(
  ".github/workflows/verify.yml",
  pending.get("crates/server/tools/verify.yml")!,
);
pending.set(
  ".gitattributes",
  Buffer.from("* text=auto eol=lf\n*.png binary\n"),
);
pending.set(
  "README.md",
  Buffer.from(
    pending
      .get("crates/server/tools/README.md")!
      .toString()
      .replaceAll("](../../../", "]("),
  ),
);
pending.set(
  ".gitignore",
  Buffer.from(
    "target/\nnode_modules/\ndist/\n.env*\n*.log\n*.pem\n*.key\n*.pfx\n*.dump\ncoverage/\ntest-results/\nplaywright-report/\n.bench/\n*.tsbuildinfo\n",
  ),
);
mkdirSync(out);
const digest = createHash("sha256");
for (const [name, bytes] of [...pending.entries()].sort(([a], [b]) =>
  a < b ? -1 : 1,
)) {
  const dest = resolve(out, name);
  mkdirSync(dirname(dest), { recursive: true });
  writeFileSync(dest, bytes, { flag: "wx" });
  digest
    .update(name + "\0")
    .update(createHash("sha256").update(bytes).digest());
}
console.log(pending.size, "files, tree SHA256", digest.digest("hex"));
