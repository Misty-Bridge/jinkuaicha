# jkc-ingest

独立 worker。无参数立即退出，server 不负责启动。支持文件和原生 Rust HTTP 两种互斥输入。外部访问默认关闭。内置演练与定时消费完全分开。

## 离线验收

在工作区根加载 02 的 rust-env.ps1。运行 cargo test -p jkc-ingest 验证纯解析及时间边界。仅在 02 的回环 PG 17 开启时执行以下命令。

~~~powershell
cargo run -p jkc-ingest -- --once
cargo run -p jkc-ingest -- --timed
cargo test -p jkc-ingest -- --include-ignored
~~~

两个演练选项固定使用 127.0.0.1:55432 的 jkc_ingest，按需加载 04 的空库 schema 和本目录 schema.sql，写一只合成 ETF。--once 顺序执行三个时点，--timed 相隔五秒。均可按 Ctrl+C 停止。tests/replay.rs 覆盖重复写、行情列表和详情，src/worker.rs 的 controlled_inbox 覆盖定时消费路径。仅供隔离合成库，禁止在有实际业务数据的库中试用。

## 定时消费契约

命令形态为 jkc-ingest --serve 配置文件路径。进程开关 JKC_INGEST_ENABLED 必须精确为 1，配置中的 enabled 必须同时为 true。以下示例保持关闭。

~~~json
{
  "enabled": false,
  "inbox": "/srv/jkc/inbox",
  "codes": ["599991"],
  "timeout_secs": 30,
  "retries": 2
}
~~~

- 从运行环境注入专用 JKC_INGEST_DATABASE_URL，强制 PostgreSQL VerifyFull。启动时不建表、不播种。部署前由维护方核对 04 schema、物化视图刷新权限和本目录 schema.sql。时钟统一为北京时间。程序缺少配置或连接失败时退出，不打印原始错误、连接信息和负载。
- 代码必须为 1 至 50 个不重复的六位数字，逐次匹配库内 LOF/ETF 并排除货币基金。固定单任务串行、两连接上限、60 秒语句预算、3 秒锁等待，时间片每次尝试限 1 至 60 秒，最多重试 2 次，退避 5 和 10 秒，跨片停止。失败记录时间片，任务成功记录和数据同事务提交。Ctrl+C 或 Unix SIGTERM 停止。
- 文件输入每五分钟检查当前时间片，启动只检查当前片。日历缺失拒绝。交易日按旧调度全天处理 qt，含午间和盘后。每天偶数整点取 lsjz 首条，交易日 20:30 取腾讯未复权 day 最近十条，次自然日 08:30 独立处理昨日归档。休市日不解析实时。归档优先日线 OHLC 及估算成交额，缺日线才用 15 点起的同日行情。文件输入只接受 day。无历史自动扩窗。
- 上游将 UTF-8 JSON 临时文件写完后原子改名为 YYYYMMDDHHmm.json，使用北京时间五分钟边界命名。每个文件为 synthetic.json 中的一个对象，示例见 tests/inbox。at 是带偏移量的采集时刻，必须在命名分钟内且不晚于当前时间。quotes 是已转码 qt 字符串数组，nav 是代码到 lsjz 完整响应的映射，bars 是腾讯日线响应。无对应任务时分别传空数组、空对象、null。每片限 4 MiB，非普通文件不接收。仅允许受控本地目录。建议在时点前准备好上游，若未到齐可在重试窗口内原子替换。
- 定时模式按任务、时间片、排序后的名单去重，缺数或脏数据回滚该任务。与演练中的 80% 保护和净值部分合并相比，正式入库要求整组完整。已成功的同片其他任务不会重做。日存和净值刷新 fund_snapshot。实时通过 store::fresh_quotes 返回交易日同日且源时间年龄在 [0,360) 秒的数据，由 02 在请求外刷新 04 的 Feed，接法见 tests/replay.rs，刷新失败或过期时撤下旧 Feed。04 的 overlay.sql 也可直接读取 ingest_point 和 fund_est_nav。

## 上线前边界

未接生产、未安装调度服务。上线前需核实上游格式、供应商授权、真实日历覆盖、批次容量、物化视图刷新耗时和保留周期。源时间相同的更正保留首值，未启动额外回补。成功回执和暂存数据目前无自动清理。

## 自主 HTTP 模式

仍须使用 --serve 和上面的进程、配置、数据库设置，另外必须显式设置 JKC_INGEST_HTTP=1。仅使用已获授权的任务和代码。未设置时只要选择了 http_jobs 即拒绝启动。下例为禁用配置，只说明结构。

~~~json
{
  "enabled": false,
  "codes": ["599991"],
  "http_jobs": ["quote", "nav", "bar", "info", "fee", "holdings", "estimate"],
  "timeout_secs": 45,
  "retries": 1
}
~~~

任务清单不可重复，不能同时设置 inbox。来源为 reqwest + rustls 固定 HTTPS 域名，不开放 URL 覆盖，不允许重定向。超时上限取 15 秒和配置值的较小者，连接上限 3 秒，单响应上限 1 MiB，串行采集，多只单基金请求间隔 250 ms。拒绝、跳转、Retry-After 会触发同域进程内暂停，数字秒数至少 300 秒，非数字或缺失按 24 小时处理。请求前检查日历、名单与成功回执，按任务提交。超时预算适用于整个时间片的一轮尝试，名单过大可能无法在预算内完成。

| 任务 | 旧版来源与时点 | 行为与差异 |
| --- | --- | --- |
| quote | qt.gtimg.cn，交易日每五分钟 | 单批最多 50，GBK。正手数 trading，零手数 suspended，缺报保旧。盘中超过或等于 360 秒拒收，午间和盘后按源时间保留，04 自行按 360 秒失效。 |
| nav | api.fund.eastmoney.com/f10/lsjz，每日偶数整点 | pageSize=5 只用首条，按实际日期归位。超过 14 个自然日或早于库内最新日期拒收。申赎状态使用 SGZT/SHZT。 |
| bar | web.ifzq.gtimg.cn，交易日 20:30 | 仅请求近 10 条，优先 day，缺失时沿用旧版 qfqday，最后一条须为当天。无 AkShare 或其他降级源。选择 quote 或 bar 后次日 08:30 执行自然昨日归档。 |
| info | fundf10.eastmoney.com/jbgk，工作日 09:00 | 更新已有名单的名称、类型、跟踪标的、规模（亿元）、成立日期。不自动扩充代码表。 |
| fee | fundf10.eastmoney.com/jjfl，工作日 09:00 | 原申购费率、首档赎回费率、限额（元）。无完整分档，申赎状态由净值任务维护。 |
| holdings | fundf10.eastmoney.com/FundArchivesDatas，周六 08:00 | 解析本季度第一张表前十持仓，保存 fund_holdings。只接受六位数字、有效权重与季度，超过 200 天拒收。没有海外代码转换或反写全局资产表。 |
| estimate | 腾讯 qt 当日 A 股与沪深指数报价 | 只读取所选基金前十持仓及 50 项旧版沪深指数名称映射，单次去重后最多 50 个标的，超限拒绝。复用 04 math::estimate。缺报价、陈旧、净值基准变更或无有效变化不发布，不用沪深 300 强行代替未知指数。09:25 至 15:10 每五分钟，之后 15:15、16 至 22 整点尝试切片。盘后价格过期拒收，无全天 Redis 刷新。 |

ingest_health 记录每个 job 和 scope 的最新 slot、status、checked_at。状态包括 running、ok、blocked、transport_error、stale、invalid、database_error、timeout；slot 总状态另有 calendar_missing、failed。只有 ingest_task 行表示任务已提交。工作进程意外中止或数据库不可达时健康记录可能滞后，巡检应同时检查时钟。无生产凭据、样本、URL 参数或返回体写入状态表。

开发测试使用 cfg(test) 强制仅回环的 Axum 模拟服务，测试中不开放任何供应商。cargo test --locked --offline -p jkc-ingest -- --include-ignored 需要 02 的本机隔离 PG 与已缓存依赖。mock::http_to_postgres 为每次执行创建独立临时 schema，成功后只释放该 schema。
