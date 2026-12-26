import vm from "node:vm";
import { readFileSync } from "node:fs";
import ts from "../web/node_modules/typescript/lib/typescript.js";

type Upstream = (path: string, init: RequestInit) => Promise<Response>;
const expected = "https://api.jinkuaicha.com";
const source = readFileSync(
  new URL("../web/functions/api/[[path]].ts", import.meta.url),
  "utf8",
);
const script = new vm.Script(
  ts.transpileModule(source, {
    compilerOptions: {
      module: ts.ModuleKind.CommonJS,
      target: ts.ScriptTarget.ES2022,
    },
  }).outputText,
);

// The real Pages handler never receives a network-capable fetch.
export function pages(upstream: Upstream, configured: string = expected, mode="identity", features="") {
  const ctx = vm.createContext({
    exports: {},
    URL,
    Request,
    Response,
    Headers,
    AbortSignal,
    crypto: globalThis.crypto,
    fetch: (target: string, init: RequestInit) => {
      const u = new URL(target);
      if (u.origin !== expected || !u.pathname.startsWith("/api/v1/"))
        throw Error("Unexpected upstream");
      return upstream(u.pathname + u.search, init);
    },
  });
  script.runInContext(ctx);
  return (request: Request): Promise<Response> =>
    ctx.exports.onRequest({ request, env: { JKC_API_ORIGIN: configured,JKC_ACCOUNT_MODE:mode,JKC_ACCOUNT_FEATURES:features } });
}
