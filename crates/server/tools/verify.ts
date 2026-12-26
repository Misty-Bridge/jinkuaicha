// Node 24. Offline validation of isolated local build only.
import { spawnSync } from "node:child_process";
import { resolve } from "node:path";
const cwd = resolve(import.meta.dirname, "../../..");
const env = { ...process.env };
for (const name of Object.keys(env)) {
  if (/^(?:DATABASE_URL$|PG|JKC_|VITE_|SQLX_)/i.test(name)) delete env[name];
}
env.CARGO_BUILD_JOBS = "1";
env.CARGO_TARGET_DIR = resolve(cwd, "target");
env.SQLX_OFFLINE = "true";
env.CARGO_NET_OFFLINE = "true";
env.npm_config_offline = "true";

function run(program: string, ...args: string[]) {
  const win = process.platform === "win32" && program === "npm";
  const result = spawnSync(
    win ? "cmd.exe" : program,
    win ? ["/d", "/c", "npm.cmd", ...args] : args,
    { cwd, env, stdio: "inherit", windowsHide: true },
  );
  if (result.error) throw result.error;
  if (result.status !== 0) process.exit(result.status ?? 1);
}
run("cargo", "fmt", "--check", "-p", "jkc-server", "-p", "jkc-operations");
run("cargo", "test", "--workspace", "--locked", "--all-features");
run("cargo", "test", "--locked", "-p", "jkc-market", "--example", "public_shadow");
run("cargo", "test", "--locked", "--manifest-path", "ops/smoke/Cargo.toml");
run("cargo", "test", "--locked", "-p", "jkc-server", "--no-default-features");
run("cargo", "build", "--locked", "-p", "jkc-server");
run("npm", "--prefix", "web", "run", "build");
run(process.execPath, "--test", "qa/pages.test.ts");
if (process.argv.includes("--browser"))
  run("npm", "--prefix", "web", "test", "--", "--workers=1");
console.log(
  "Local verification passed. Database and migration suites are separate.",
);
