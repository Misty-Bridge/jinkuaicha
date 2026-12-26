import { execFileSync } from "node:child_process";
import { createHash } from "node:crypto";
const git = (...args: string[]) => execFileSync("git", args);
git("diff", "--cached", "--check");
const digest = createHash("sha256");
const lines = git("ls-files", "-sz").toString().split("\0").filter(Boolean);
for (const record of lines) {
  const [mode, oid, stage, file] = record.split(/[ \t]/);
  if ((mode !== "100644" && mode !== "100755") || stage !== "0" || !file)
    throw Error("Unexpected index entry");
  digest.update(file + "\0").update(
    createHash("sha256")
      .update(git("cat-file", "blob", oid))
      .digest(),
  );
}
const hash = digest.digest("hex");
console.log(lines.length, "files, index SHA256", hash);
if (!lines.length || (process.argv[2] && process.argv[2] !== hash))
  throw Error("Unexpected index digest");
