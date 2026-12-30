# 离线重建和事后核验

本目录不依赖签收服务。默认采用标准库脚本和 C++20，按上级说明从本目录构建即可。独立保留原文及其 SHA256、真实签收时间、解码版本、日期规则和预先声明的缺项。下列路径代表调用者核验过的本地输入。输出路径选新的空位置，不要复用已封存的目录。文件为 UTF-8，代码字段始终按六位字符串读取，日期为 YYYY-MM-DD。

## 名单与净值

```sh
python3 -B cohort.py snapshot.csv "$ASOF" prior.txt new-cohort --limit 100 --overlap other.txt
python3 -B panel.py nav codes.txt raw "$START" "$END" new-nav.csv
```

- snapshot.csv 含 code、board、date、unit、scope、shares、nav、reason。仅用同一日、同份额的场内份额（unit 为 shares，scope 为 listed_shares）和元每份单位净值相乘。board 为 ETF 或 LOF，reason 为空或 recovered 才可排入已核名次。缺项、货币类等另填不为空的原因。各板按金额降序、同值代码升序。该算法以已清洗的资料为输入，不审核原始公告或授予期初资格。
- prior.txt 是固定的前一实验代码列表，--overlap 可重复指定额外代码名单。输出 rank.csv、tail.txt、transfer.txt、unranked.txt、already_used.txt。尾部名单先排除各板前 K 名与既用原名单，转移子集再排除其他已用代码。后验子集不可作当时可见的特征。
- codes.txt 一行一个代码。每日净值源放在 raw/CODE 下，latest 存小写 SHA256，另含同名散列的 .js 原文和 .utc 时区明确的接收时间。检查 fS_code 和 Data_netWorthTrend，只在指定闭区间构造序列。确无原文的对象可用 --missing missing.csv 提交含 code、reason 的事前缺项表。保留这些对象的名单和缺失分母。
- nav 为原始单位净值，return_pct 为原文日涨幅百分数。区间首行收益空，adjusted_nav 从 1 开始按原涨幅连乘。event 只标记原文字段，不再套用现金分配或拆分。available_at 是该版本在本地的实际收到时间，pit=0。历史代理若采用下一自然日 08 时的可见假定，调用者需逐日、逐交易时钟严格解锁。非交易日记录保留经济日，不补交易日因子。
- C++ 的 build/funds ROOT codes.txt offline 重建 ROOT/raw 内的完整旧格式序列，另需 Data_fluctuationScale。它与限窗脚本的起始归一化和规模字段用途不同。供应商规模不能直接替代同份额的场内规模。此接口会写入 ROOT 下的 train、universe 和 coverage.csv，使用一次性副本。

## 独立成交层

```sh
python3 -B panel.py market roster.csv calendar.csv inputs new-price.csv
```

roster.csv 必须含 code、market（sh 或 sz）、board。calendar.csv 的 date 为已核、严格递增的开市日。每个 inputs/市场前缀加代码 目录含 source 原文、version.json 及 data.csv。版本信息含 url、原文 hash、实际接收时间 at，推荐同时固定 normalized_sha256。日线表含 date、open、high、low、close、volume、amount。价格为未复权元每份，量以份计，额以元计。全名单与日历做笛卡尔积，每行保留原始状态，不把无源、缺行、来源零量或量额冲突判作停牌。正成交要求有效开高低收、量额为正、金额落在成交量乘最低至最高价的区间，容许一元舍入。收盘成交只能在估值与无价格特征冻结后读取。

如有对应原文，可选执行 python3 -B replay_price.py "$SYMBOL" "inputs/$SYMBOL"。该命令调用另装的 AKShare 1.18.56 的 fund_etf_hist_sina，使用本地原文替代其 HTTP 读取，只检查现有 CSV 与适配器输出是否一致。拨号受限时可在禁网环境运行。原验证环境为 pandas 2.3.3、NumPy 2.2.6、requests 2.33.1、mini-racer 0.14.1。只统一 CRLF 与 LF，版本或数据差异须另行核对。

## 事后证据

```sh
python3 -B event_check.py new-nav.csv actions.csv identity.csv new-review.csv
printf '%s\n' '{"holdings_cents":[40,60],"caps_cents":[70,40],"allowed":[3,1]}' | build/holding-bounds
```

actions.csv 含 code、date、action、cash、split、source_version。cash 是每份现金额，拆分日为零，split 是每原份对应的新份数，分红日为一。identity.csv 含 code、body_code、title_ok、version，分别表示请求代码、来源正文所示代码、标题是否经核和该来源 SHA256。不能仅凭 URL 宣称同一份额。比较 (当日单位净值 × 拆分倍数 + 现金) / 前次单位净值 − 1 与原文涨幅的绝对差，单位为基点。来源身份、类型和一基点含边界的精度均相符才标 consistent，此标记不替代独立公告。异常单独核验，不能倒灌估计器。复杂同日多重事件需独立裁决。

holding-bounds 从标准输入逐行接收 JSON。以整数分表示一至十只股票市值、至多十九个行业容量。allowed 的每个整数是股票候选行业的位掩码，最低位代表第一个行业。动态规划计算容许的逐股分配方案数和各行业逐项可达界。零方案只返回 assignments=0。容量上界不要求前十占满整个行业。不同项的极值未必可同时实现。仅供事后查证。

## 可选接口

- build/nav_watch --asof ROOT DAY UTC_CUTOFF 可重放已核的本地事件流，截止时刻形如 2020-01-06T07:05:00Z，须与北京时间 DAY 相符。验毕时刻与截止相等仍未解锁。研究签收不会生成正式首发证明。
- build/style-fetch ROOT codes.txt DATE offline 对已存的季末持仓候选做完整度、代码和权重检查。适配范围限 2020 至 2026 年一季末与三季末。仍须用报告原件核对日期、份额、组合范围和分母。
- 仅在自行获准调用相应来源的前提下，可单独构建 -DML07_HTTP_ENABLED=ON，需 libcurl 开发文件。该模式额外编译 vintage 和 evidence，也启用研究用增量获取。访问频率、上游使用条件、资料去向和审核由调用方控制。自动测试仍只重放本地合成数据。研究 HTTP 入口不作为生产服务的供数授权。
