import { z } from "zod";
// Set before constructing any schema. The CSP forbids the dynamic code probe.
z.config({ jitless: true });
const date = z
  .string()
  .regex(/^\d{4}-\d{2}-\d{2}$/)
  .refine(
    (d) =>
      Number.isFinite(Date.parse(d)) &&
      new Date(d).toISOString().slice(0, 10) === d,
  );
const time = z.string().regex(/^([01]\d|2[0-3]):[0-5]\d:[0-5]\d$/);
const digest = z.string().regex(/^[0-9a-f]{64}$/);
const amount = z.number().positive();
const n = z.int().nonnegative().max(126);
const text = z.string().trim().min(1).max(160);
const weights = z
  .array(z.number().min(0).max(1))
  .min(2)
  .max(32)
  .refine((v) => Math.abs(v.reduce((a, b) => a + b, 0) - 1) < 0.000001);
const exposure = z
  .strictObject({
    version: digest,
    weights,
    n: z.int().min(126).max(252),
    rmse_bp: z.number().nonnegative(),
    r2: z.number().max(1.000001).optional(),
    from: date,
    to: date,
    previous: weights.optional(),
    previous_version: digest.optional(),
  })
  .refine(
    (x) =>
      x.from <= x.to &&
      !!x.previous === !!x.previous_version &&
      (!x.previous || x.previous.length === x.weights.length),
  );
const counts = {
  complete: n,
  answered: n,
  checked: n,
  pending: n,
  unavailable: n,
};
const sides = z
  .strictObject({ ...counts, correct: n.optional() })
  .refine(
    (x) =>
      (x.correct != null) === x.checked >= 60 &&
      (x.correct == null || x.correct <= x.checked),
  );
const points = z
  .strictObject({ ...counts, mae_bp: z.number().nonnegative().optional() })
  .refine((x) => (x.mae_bp != null) === x.checked >= 60);
const sign = z
  .strictObject({
    answered: n,
    checked: n,
    wrong: n,
    pending: n,
    unavailable: n,
  })
  .refine(
    (x) =>
      x.checked + x.pending + x.unavailable === x.answered &&
      x.wrong <= x.checked,
  );
const recent = z
  .strictObject({
    base: n,
    from: date,
    to: date,
    nav: points,
    direction: sides,
    premium: sign,
    discount: sign,
    errors: z.array(z.tuple([date, z.number().nonnegative()])).max(126),
  })
  .refine((r) => {
    const e = r.errors;
    return (
      r.base > 0 &&
      r.from <= r.to &&
      e.length === r.nav.checked &&
      (["answered", "checked", "pending", "unavailable"] as const).every(
        (k) => r.premium[k] + r.discount[k] === r.direction[k],
      ) &&
      (r.direction.correct == null ||
        r.direction.correct + r.premium.wrong + r.discount.wrong ===
          r.direction.checked) &&
      [r.nav, r.direction].every(
        (x) =>
          x.complete <= r.base &&
          x.answered <= x.complete &&
          x.checked + x.pending + x.unavailable === x.answered,
      ) &&
      e.every(
        ([d], i) => d >= r.from && d <= r.to && (!i || e[i - 1][0] < d),
      ) &&
      (r.nav.mae_bp == null ||
        Math.abs(e.reduce((s, a) => s + a[1], 0) / e.length - r.nav.mae_bp) <
          1e-7)
    );
  });
const statuses = [
  "pending",
  "no_release",
  "expired",
  "bounds_invalid",
  "input_missing",
  "insufficient_history",
  "unqualified",
] as const;
const decision = z.union([
  z
    .strictObject({
      status: z.literal("accepted"),
      estimate: amount,
      lower: amount,
      upper: amount,
      empirical: z.strictObject({
        lower: amount,
        upper: amount,
        n: z.int().min(60).max(126),
      }),
    })
    .refine(
      (x) =>
        x.lower <= x.estimate &&
        x.estimate <= x.upper &&
        x.empirical.lower <= x.empirical.upper,
    ),
  z.strictObject({
    status: z.enum([...statuses, "anchor_better", "risk_high"]),
  }),
]);
const fund = z
  .strictObject({
    code: z.string().regex(/^\d{6}$/),
    name: text,
    kind: z.enum(["ETF", "LOF"]),
    anchor: z.strictObject({ value: amount, date }).optional(),
    price: amount.optional(),
    price_time: time.optional(),
    nominal_bp: z.number().optional(),
    adjusted_bp: z.number().optional(),
    nav: decision,
    direction: z.enum([
      ...statuses,
      "price_missing",
      "price_expired",
      "abstain",
      "parity",
      "crosses_parity",
      "premium",
      "discount",
    ]),
    recent: recent.optional(),
    style: exposure.optional(),
  })
  .refine((f) => {
    const price = f.price != null;
    const side = f.direction === "discount" || f.direction === "premium";
    const pt = f.nav.status === "accepted";
    if (f.price != null && f.anchor) {
      const valid = (bp: number | undefined, value: number) =>
        bp != null && Math.abs((f.price! / value - 1) * 1e4 - bp) < 1e-6;
      if (
        !valid(f.nominal_bp, f.anchor.value) ||
        (side &&
          f.nav.status === "accepted" &&
          !valid(f.adjusted_bp, f.nav.estimate))
      )
        return false;
    }
    return (
      (f.adjusted_bp != null) === (pt && side && price) &&
      price === !!f.price_time &&
      price === (f.nominal_bp != null) &&
      (!price || !!f.anchor) &&
      (!pt || (!!f.style && !!f.anchor)) &&
      (!side || (price && !!f.style)) &&
      (!["price_expired", "price_missing"].includes(f.direction) || !price) &&
      (!["abstain", "parity", "crosses_parity"].includes(f.direction) ||
        (price && !!f.style))
    );
  });
const weekly = z.strictObject({
  status: z.enum(["candidate", "active"]),
  version: digest,
  from: date,
  until: date,
  sealed: z.string().regex(/^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d$/),
  training_end: date,
});
export const snapshot = z
  .strictObject({
    schema: z.literal("style.c5.v1"),
    strategy: z.literal("strict-z2.v1"),
    scope: z.enum(["local", "paper", "forward"]),
    calendar: text,
    source: text,
    rights: z.enum(["local_only", "paper_only", "derived_only"]),
    version: digest,
    series: digest,
    rule: digest,
    ids: z.array(text).min(2).max(32),
    day: date,
    clock: time,
    mode: z.enum(["decision", "reference"]),
    generated_ms: z.int().positive(),
    stale: z.boolean(),
    model: weekly.optional(),
    funds: z.array(fund).min(1).max(250),
  })
  .refine((d) => {
    const m = d.model;
    const cut = Date.parse(d.day + "T" + d.clock + "+08:00");
    if (
      d.generated_ms < cut ||
      d.generated_ms - cut >= 5000 ||
      new Set(d.ids).size !== d.ids.length ||
      new Set(d.funds.map((f) => f.code)).size !== d.funds.length
    )
      return false;
    if (
      m &&
      !(
        m.from < m.until &&
        m.training_end < m.from &&
        m.sealed.slice(0, 10) < m.from &&
        m.sealed <= d.day + " " + d.clock &&
        (m.status === "active"
          ? d.mode === "decision" && m.from <= d.day && m.until > d.day
          : d.mode === "reference" && d.scope === "local" && m.from > d.day)
      )
    )
      return false;
    if (
      d.rights !==
      (d.scope === "local"
        ? "local_only"
        : d.scope === "paper"
          ? "paper_only"
          : "derived_only")
    )
      return false;
    return d.funds.every(
      (f) =>
        (!f.anchor || f.anchor.date <= d.day) &&
        (!f.price_time || f.price_time <= d.clock) &&
        (!f.style ||
          (!!m &&
            f.style.weights.length === d.ids.length &&
            f.style.to <= m.training_end)) &&
        (!f.recent || f.recent.to < d.day) &&
        ((m?.status === "active" && !d.stale) ||
          (f.nav.status !== "accepted" &&
            ![
              "premium",
              "discount",
              "abstain",
              "parity",
              "crosses_parity",
            ].includes(f.direction))) &&
        (!d.stale || !f.price),
    );
  });
export type Fund = z.infer<typeof fund>;
export type Snapshot = z.infer<typeof snapshot>;
export type Recent = z.infer<typeof recent>;
