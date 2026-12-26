// Same units and rounding as crates/market/src/profit.rs.
export type Costs = { capital: string; commission: string; minimum: string };
export type ProfitBasis = {
  premium: number | null | undefined;
  fee: number | null | undefined;
  limit?: number | null;
  halted?: boolean | null;
  blocked?: boolean;
};
export type ProfitResult =
  | { available: false; reason: string }
  | { available: true; capital: number; amount: number; rate: number };
function fixed(value: string, digits: number) {
  if (value.length > 48 || !/^\d+(?:\.\d*)?$/.test(value)) return null;
  const [whole = "", part = ""] = value.split(".");
  const frac = part.replace(/0+$/, "");
  if (frac.length > digits || BigInt(whole) >= 100000000000000n) return null;
  return BigInt(whole + frac.padEnd(digits, "0"));
}
export function costErrors(c: Costs) {
  return {
    capital: !fixed(c.capital, 2) ? "本金须大于零，最多两位小数" : "",
    commission:
      fixed(c.commission, 4) === null ? "佣金率须为非负数，最多四位小数" : "",
    minimum:
      fixed(c.minimum, 2) === null ? "最低佣金须为非负数，最多两位小数" : "",
  };
}
export function halfEven(value: bigint, denominator: bigint): bigint {
  if (value < 0n) return -halfEven(-value, denominator);
  const q = value / denominator,
    twice = (value % denominator) * 2n;
  return twice > denominator || (twice === denominator && q % 2n === 1n)
    ? q + 1n
    : q;
}
export function computeProfit(b: ProfitBasis, c: Costs): ProfitResult {
  const no = (reason: string): ProfitResult => ({ available: false, reason });
  const max = fixed(c.capital, 2),
    commission = fixed(c.commission, 4),
    minimum = fixed(c.minimum, 2);
  if (!max || commission === null || minimum === null)
    return no("本金须大于零，金额最多两位小数，佣金率最多四位小数");
  if (b.halted) return no("停牌，暂不测算");
  const missing = "缺少折溢价、费率或有效输入，无法测算";
  if (b.premium == null) return no(missing);
  const premium = fixed(String(Math.abs(b.premium)), 4);
  if (premium === null) return no("缺少有效的四位折溢价依据");
  if (premium === 0n) return no("无折溢价");
  const buy = b.premium > 0;
  const limit = buy && b.limit != null ? fixed(String(b.limit), 2) : null;
  if (buy && b.limit != null && limit === null) return no("申购上限无效");
  if (b.blocked || limit === 0n) return no(buy ? "暂停申购" : "暂停赎回");
  const capital = limit !== null && limit < max ? limit : max;
  const fee = fixed(String(b.fee), 4);
  if (fee === null) return no(buy ? "缺少有效申购费率" : "缺少有效赎回费率");
  const scale = 100000000n;
  const raw = capital * commission,
    actual = raw > minimum * scale ? raw : minimum * scale;
  const net = capital * (premium - fee) * 100n - actual;
  if (net <= 0n)
    return no(buy ? "交易成本高于溢价收益" : "交易成本高于折价收益");
  const amount = halfEven(net, scale),
    rate = halfEven(net, capital * 100n);
  if ([capital, amount, rate].some((v) => v > BigInt(Number.MAX_SAFE_INTEGER)))
    return no("数值超出精确显示范围");
  return {
    available: true,
    capital: Number(capital) / 100,
    amount: Number(amount) / 100,
    rate: Number(rate) / 10000,
  };
}
const yuanFormat = new Intl.NumberFormat("zh-CN", {
  minimumFractionDigits: 2,
  maximumFractionDigits: 2,
});
export function quoteResult(r: ProfitResult) {
  if (!r.available) return r.reason;
  const yuan = (v: number) => yuanFormat.format(v) + "元";
  return (
    "本金 " +
    yuan(r.capital) +
    " · 预计差额 " +
    yuan(r.amount) +
    " · " +
    r.rate.toFixed(4) +
    "%"
  );
}
