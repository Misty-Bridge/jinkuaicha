/** Read-only initial export check. Never print file names, matched text or Git metadata values. */
import { execFileSync } from "node:child_process";
import { createHash } from "node:crypto";
import { lstatSync, readFileSync, readdirSync, realpathSync } from "node:fs";
import { resolve, join } from "node:path";

function audit() {
  const [dir, ...flags] = process.argv.slice(2);
  if (!dir || flags.some((f) => f !== "--built" && !/^[a-f0-9]{64}$/.test(f)))
    throw Error();
  const expected = flags.find((f) => f !== "--built");
  const root = realpathSync(dir);
  const problems = new Map<string, number>();
  const flag = (name: string) =>
    problems.set(name, (problems.get(name) ?? 0) + 1);
  const git = (...args: string[]) =>
    execFileSync(
      "git",
      ["--no-optional-locks", "--no-replace-objects", ...args],
      {
        cwd: root,
        stdio: ["ignore", "pipe", "ignore"],
        maxBuffer: 16 * 1024 * 1024,
      },
    );
  if (
    !lstatSync(join(root, ".git")).isDirectory() ||
    realpathSync(git("rev-parse", "--show-toplevel").toString().trim()) !== root
  )
    throw Error();
  if (git("symbolic-ref", "--short", "HEAD").toString().trim() !== "main")
    flag("branch");
  if (git("for-each-ref", "--format=%(objecttype)").length) flag("refs");
  if (git("remote").length) flag("remote");
  if (git("rev-list", "--all", "--count").toString().trim() !== "0")
    flag("history");
  const manifest = "crates/server/tools/files.txt";
  const entries = git("ls-files", "--stage", "-z")
    .toString()
    .split("\0")
    .filter(Boolean);
  const index = new Map<string, string>();
  for (const line of entries) {
    const m = /^100(?:644|755) ([a-f0-9]+) 0\t([^\0]+)$/.exec(line);
    if (!m) {
      flag("mode");
      continue;
    }
    index.set(m[2], m[1]);
  }
  const ids = new Set(index.values());
  const objects = git(
    "cat-file",
    "--batch-all-objects",
    "--batch-check=%(objecttype) %(objectname)",
  )
    .toString()
    .trim()
    .split("\n");
  for (const o of objects) {
    const [kind, id] = o.split(" ");
    if (kind !== "blob" || !ids.has(id)) flag("other-object");
  }
  if (!index.has(manifest)) throw Error();
  const allow = new Set([
    ...git("cat-file", "blob", index.get(manifest)!)
      .toString()
      .trim()
      .split(/\r?\n/),
    ".gitattributes",
    ".gitignore",
    "README.md",
    ".github/workflows/verify.yml",
  ]);
  const children = new Set<string>();
  for (const path of allow) {
    const bits = path.split("/");
    for (let i = 1; i < bits.length; i++)
      children.add(bits.slice(0, i).join("/"));
    if (!index.has(path)) flag("not-staged");
  }
  const skips = new Set([
    "target",
    "web/node_modules",
    "qa/node_modules",
    "crates/identity/cloud/node_modules",
    "qa/target",
    "web/dist",
    "web/test-results",
    "web/playwright-report",
  ]);
  let skipped = 0;
  const disk = new Set<string>();
  function walk(parent: string) {
    for (const ent of readdirSync(resolve(root, parent), {
      withFileTypes: true,
    })) {
      const name = parent ? parent + "/" + ent.name : ent.name;
      if (name === ".git") continue;
      if (ent.isSymbolicLink()) {
        flag("link");
        continue;
      }
      if (ent.isDirectory()) {
        if (flags.includes("--built") && skips.has(name)) {
          skipped++;
          continue;
        }
        if (!children.has(name)) {
          flag("extra-directory");
          continue;
        }
        walk(name);
      } else if (!ent.isFile() || !allow.has(name) || !index.has(name))
        flag("extra-file");
      else disk.add(name);
    }
  }
  walk("");
  const digest = createHash("sha256");
  for (const [name, id] of index) {
    if (!disk.has(name) || !allow.has(name)) {
      flag("not-allowed-or-missing");
      continue;
    }
    if (
      /(^|\/)(\.env|\.git\/|\.pg-|target\/|node_modules\/|dist\/|test-results\/|coverage\/|legacy-only\/)|\.(?:pem|pfx|key|sqlite|dump|log|csv|bak|exe|dll|py|mjs|zip|db)$/i.test(
        name,
      )
    ) {
      flag("forbidden-path");
      continue;
    }
    const file = resolve(root, name),
      st = lstatSync(file);
    if (st.nlink !== 1 || st.size > 4194304 || realpathSync(file) !== file) {
      flag("unsafe-file");
      continue;
    }
    const diskData = readFileSync(file);
    // Confirm Git blob identity without loading unapproved objects.
    const blobId = (body: Buffer) =>
      createHash(id.length === 64 ? "sha256" : "sha1")
        .update("blob " + body.length + "\0")
        .update(body)
        .digest("hex");
    let data = diskData;
    if (blobId(data) !== id) {
      const normalized = Buffer.from(
        data.toString("utf8").replace(/\r\n/g, "\n"),
      );
      if (blobId(normalized) === id) {
        flag("line-ending-difference");
        data = normalized;
      } else {
        flag("disk-index-difference");
        continue;
      }
    }
    digest
      .update(name + "\0")
      .update(createHash("sha256").update(data).digest());

    if (["web/public/brand.png", "web/public/brand-512.png"].includes(name)) {
      if (
        data.subarray(0, 8).toString("hex") !== "89504e470d0a1a0a" ||
        /tEXt|iTXt|zTXt|eXIf/.test(data.toString("latin1"))
      )
        flag("image-review");
      continue;
    }
    const body = new TextDecoder("utf-8", { fatal: true }).decode(data);
    if (
      /\x00|[A-Z]:[\\/]+Users[\\/]|(?<![\w-])\/(Users|home)\/[^/\s"]+\/|:(?:\/\/)[^/\s:@]+:[^/\s@]+@/i.test(
        body,
      )
    )
      flag("binary-path-or-uri");
    if (
      /-----BEGIN (?:[A-Z]+ )?PRIVATE KEY-----|(?:AKIA|LTAI)[A-Z0-9]{16,}|(?:github_pat_|gh[pousr]_)[\w-]{24,}|eyJ[\w-]{20,}\.[\w-]{20,}\.|\$2[aby]\$\d\d\$[.\w/]{53}/i.test(
        body,
      )
    )
      flag("credential-review");
    if (/(?<![\da-z])1[3-9]\d{9}(?![\da-z])/i.test(body)) flag("phone-review");
    for (const m of body.matchAll(/[\w.-]+@([\w.-]+\.[a-zA-Z]{2,})\b/g)) {
      if (
        !/(^|\.)example\.(net|org|com|invalid)$|\.(test|invalid)$/i.test(m[1])
      )
        flag("email-review");
    }
    if (
      /(?:^|[^a-z])(?:[A-Z]:[\\/]+(?:Documents and Settings|Users|开发)[\\/]|file:\/\/\/(?:[a-z]:|Users\/)|\/mnt\/[a-z]\/Users\/|\\\\[^\\\s]+\\Users\\)/i.test(
        body,
      )
    )
      flag("private-path-review");
    if (
      /github\.com\/[\w.-]+\/[\w.-]*lof-premium-tracker\b|\b(?:DATABASE_URL|ACCESS_KEY_SECRET|SECRET_ACCESS_KEY|SESSION_SECRET)\s*[:=]\s*["'][\w+\/.=-]{20,}["']|https?:\/\/[^\s"'<>]+[?&](?:token|access_key|signature)=[a-z0-9%_-]{12,}/i.test(
        body,
      )
    )
      flag("public-source-review");
    if (name.endsWith("package-lock.json")) {
      const lock = JSON.parse(body);
      for (const [key, v] of Object.entries<{
        resolved?: string;
        integrity?: string;
      }>(lock.packages))
        if (
          key &&
          (!v.integrity ||
            !v.resolved?.startsWith("https://registry.npmjs.org/"))
        )
          flag("unverified-npm-entry");
    }
  }
  try {
    git("diff", "--cached", "--check");
  } catch {
    flag("whitespace");
  }
  const hash = digest.digest("hex");
  if (expected && expected !== hash) flag("unexpected-digest");
  console.log({
    files: index.size,
    objects: objects.length,
    skipped,
    sha256: hash,
    compared: !!expected,
    findings: Object.fromEntries(problems),
  });
  if (problems.size) process.exitCode = 1;
}
try {
  audit();
} catch {
  console.error(
    "Audit incomplete. Supply a fresh staged repository and optional SHA256 / --built.",
  );
  process.exitCode = 2;
}
