# jkc-market

只读行情服务。server 合并 router(Option<PgPool>)，无数据库时有效查询返回 503。with_feed 接受线程安全的回调，每次请求只读同一份 Feed。上游负责交易日历、缓存时效、切片来源与交易状态，默认 router 直接读取 ingest_point 与 fund_est_verified，不依赖进程内注入。with_feed 为独立替换模式，仅接收报价，忽略未绑定切片凭据的外部估算。模块不发起外部采集，不运行迁移。

## 数据库

schema.sql 仅供空白隔离库建表。依据 backend-v2/migration.py 与 migrate_est_nav.sql，包含 fund_daily.suspension_status 和 fund_est_nav.snapshot_time。已有库请核对模型、权限、交易日历、视图刷新与索引，不要直接执行。要求 fund_snapshot 每代码唯一，fund_daily 主键 (code, trade_date)，fund_est_nav 主键 (code,trade_date,snapshot_time)。可选列走 pg_attribute 白名单。非空最新收盘日、最近非空净值日期和最近三条日线分别取值，不能混成一次非空过滤。

## 读取口径

- GET /api/v1/funds。page 从 1 开始，size 默认 50、范围 1 到 100，超限 422。search 按名称或代码 LIKE，保留旧通配符。fund_type 精确匹配，filter_mode=lof 或 etf 走多归属分类。codes 支持逗号分隔至多 100 个公开代码。watchlist 未接认证，拒绝并返回 401。
- premium_min、premium_max、turnover_min、amount_max 和 meta.kpi 以快照为准。amount_min 取昨日和实时成交额较大者，默认排除停牌、明确暂停申购和无确认溢价的记录。显式 show_suspended=true、show_unpurchasable=true、show_missing_premium=true 分别恢复各项。排序默认 amount desc，其他字段见 lib.rs 的 SORT。空值末尾，同分代码升序。数据库先统计全部候选，再取当前页，空页仍有统计。估算排序使用有凭据的估算和可用最新价格。普通溢价筛选和排序按四位快照，展示按确认净值重算两位。
- /batch?codes= 至多 50 个，/rankings 首 50。/{code} 增补费用和持仓，/{code}/holdings 兼容 pct 和 weight。/{code}/chart?days=30 最近 1 到 365 行升序。/{code}/est_nav 和列表使用同一切片资格条件，缺失返回 null。没有外部资产报价时不补持仓涨跌。
- /{code}/profit 预计收益沿用原算法，commission_rate 万分数默认 1.5，最多四位小数。commission_min 默认 5 元，max_capital 默认 1000 元，金额最多两位小数。普通十进制入参，整数分与四位费率定点计算，最终半偶舍入。缺对应方向费率时返回 available=false 和 reason，数值零仅为兼容占位。实际零费率可计算。折价方向仅看赎回限制，申购限额只用于溢价方向。暂停申购同时识别 suspended 和中文状态。结果仅为规则测算。
- GET /api/v1/assets 支持 page、size、search、asset_type。/{code}、/{code}/chart、/{code}/funds 返回详情、按日行情、分页关联报告。
- data_timestamp 是 UTC 响应生成时间。trade_date 为收盘日，nav_date 为实际净值日。历史估算仅使用首片基准未变且中国标准时间 15:10:00 以内最后一片，无窗口内记录取首片并保留真实时间。缺切片表或时间列时图表仅返回日线与空估算。仅同日正净值计算误差。估算和溢价兼容旧 Python 二进制浮点及半偶舍入，不能用 PostgreSQL round(numeric) 或 JS Math.round 直接代替。

## 复验

从 jkc-next 运行以下命令。集成测试只访问分配的本机 jkc_market 数据库，单连接创建事务内临时测试结构并回滚。独立 PGlite 对照需 Node 24 与 npm，执行 PostgreSQL 查询与旧窗口基线，并对照四类舍入行为。

~~~powershell
. .\crates\server\rust-env.ps1
cargo test --locked -p jkc-market
cargo test --locked -p jkc-market -- --include-ignored --nocapture
cargo clippy --locked -p jkc-market --all-targets -- -D warnings
Set-Location crates/market
npm install --prefix tests/.bench --ignore-scripts --no-audit --no-fund @electric-sql/pglite@0.6.4
node tests/bench.ts
~~~

采集模块可用独立合成回放测试核对 599991 的收盘价 1.1、确认净值 1、溢价 10%、100 手、11000 元及换手 2%。

## 实时数据与通知

默认 router 对照 trade_calendar 只读中国当日交易记录。价格源为 ingest_point 的 qt 行，observed 是中国标准时间。估算源为 fund_est_verified 的 snapshot_time（带时区），限基准等于快照及当日首片、估算有意义。两者都要求非未来、同一上海日期且未满 360 秒。价格失效退到收盘价，price_source 从 qt 变为 snapshot，price_time 为空，收盘日期见 trade_date。完全缺价显示 missing。估算过期时 est_nav、est_source 和时间为空，历史图表另遵守收盘规则。列表的 realtime_available 表示当前页至少有一条有效报价。查询依赖表不存在或缺只读权限时不把历史值冒充实时。

- GET /api/v1/data/fund/{code}、/api/v1/data/asset/{code}、/api/v1/data/batch?codes=1,2 延续公开只读授权。fields 逗号分隔，返回 trade_date，非法或缺少的列列入 ignored_fields。from_date、to_date 默认为上海今天往前 60 天至今天，闭区间，逆序交换，未来截到今天。page 默认 1，limit 默认 60，最大 100，批量最多 20 个基金且总行数受分页约束。
- GET /api/v1/stream 为公共 SSE。每路由实例最多 32 条连接，超限 429。ready 后每十秒一次 heartbeat 或 market，至多 12 帧，建议五秒后重连。所有连接共用十秒检测缓存，仅通知刷新，不承诺逐笔送达。检测快照行数、最新交易日、价格净值及成交额合计、有效报价和切片计数与时间总和，合计相消可能漏报。页面加载及重连后应重查当前页。

## 只读核对

单独使用现有只读连接，不传入连接串。先确认当前角色和 search_path 指向待核对的行情 schema；在旧库和新库分别执行。完整核对事务使用 REPEATABLE READ READ ONLY，锁等待 500ms、每条语句 4s，末尾 ROLLBACK。使用 psql 时加 -X -v ON_ERROR_STOP=1 -f 指向文件，失败即退出，不扩展超时或补数据。只记录计数、日期和列类型，禁止导出行、账号或私密日志。没有相关授权时只在本地临时表复验。

1. 先执行 reconcile.sql。主表沿用 fund_category、fund_snapshot、fund_daily、fund_fee、fund_holdings 与 trade_calendar。检查 snapshot_rows 和 snapshot_codes 一致，再对照 category_members、api_total、legacy_page、with_rate、after_suspension、legacy_default，差分对应无快照、旧客户端首屏截断、缺溢价、停牌和明确暂停申购。旧 LOF/ETF 配置分别最多 600/2400；这两个上限只模拟旧页面，不能替代实际分类数。dual_membership 是双归属，两个板块不能直接相加。new_hide_suspended 只剔除停牌。旧版与默认新版均可能受活跃行情覆盖，前端缓存五分钟，缺同一时点时只能解释差异来源。停牌、申购字段缺失时脚本按未知保留。snapshot_diff、nav_after_close 和 premium_diff 如非零先排查对应更新顺序与精度；prior_nav 是确认净值滞后，不能直接判错。
2. 只有 ingest_point.observed 为上海本地 timestamp、fund_est_nav.snapshot_time 为 timestamptz、ingest_health.checked_at 存在且 fund_est_verified 视图可读时，才执行 reconcile_worker.sql。旧报价缓存由 ingest_point 的 qt 行替代；lsjz 归位到 fund_daily.nav/nav_date，日线与归档刷新 fund_snapshot，资料、费率、持仓仍从 fund_info、fund_fee、fund_holdings 读取；估算和凭据同事务写入 fund_est_nav、fund_est_evidence，从 fund_est_verified 校验有效期和开盘基准；任务回执 ingest_task 和最近状态 ingest_health 独立于用户库。estimate_before_portfolio_guard 是按时间和基准合格的上界。默认读链路另外排除 QDII、境外标记和最新持仓映射中非沪深或市场不明的代码。旧切片图表采用同样防线；缺映射表或无读权限时仅展示日线。保护逻辑无法证明旧切片的历史持仓完整。
3. 对比同一上海业务日同一行情批次的两个系统，休市日实时合格数应为零。日存尚未完成时记录价、净值和估算各自日期。只在许可的内部环境按相同参数查两组列表的 meta.total、meta.kpi.valid_count；不把当前页 data.length 当作总数。不以浏览器某一次看到的条数作为验收常数。

## 本地收盘快照实验

示例程序不挂 server，不读取连接配置，不访问供应商，不上传或注册服务。固定连接本机回环 jkc_market，未传参数默认关闭。使用独立本地目录，文件名只接受 ASCII 字母、数字、点、短横和下划线，必须以 .json 结尾，拒绝路径、软链接与覆盖。运行示例时显式指定输出文件才会写文件。

~~~powershell
. .\crates\server\rust-env.ps1
cargo build --locked --offline -p jkc-market --example public_snapshot
$tool = Join-Path $env:CARGO_TARGET_DIR 'debug/examples/public_snapshot.exe'
& $tool
& $tool --bench
& $tool --bench example-synthetic.json
& $tool --verify example-synthetic.json
~~~

--export FILE.json 只读本地已准备好的行情库。--bench 只用单连接临时表并复验两份对照 SQL，合成文件的 source 为 synthetic，永远不能作为正式行情。--verify 在无数据库下可运行。输出 jkc-closing-v1，按分类生成 lof、etf 代码升序数组，允许跨组同码。只读基金代码、名称、市场、基金类型、收盘日、净值日、收盘价、净值、四位确认溢价、三日均溢、成交量额、涨跌幅、换手率、停牌及申购标识。无用户、持仓、源报文或实时估算。缺日线时保留缺项，净值日取与同一收盘行匹配的实际日期。

- expected_close 为交易日历中截至生成时点最近已过上海 15 时的交易日，逐行 trade_date 和 nav_date 为实际数据日期。generated_at 是导出时刻，不重置价格有效期。
- 缺价格、净值或相应日期为 missing；收盘日落后或净值落后超过 14 日为 stale；其余为 current。该标签只描述导出时状态。暂用最近应收盘日 15 时起 96 小时为硬上限，覆盖一般周末，长假保守停止使用。两项阈值为本地实验选择，正式采用前需确认。
- 单组最多 10000 条，总计不超过 8 MiB，空组、无有效行、额外字段、同组重复、非升序、时间矛盾、溢价矛盾或已过期均返回失败。结构和一致性校验不提供来源认证。此实验不接前端，不包含发布或网络回退机制。

## 自选集合

POST /api/v1/funds/query 不接受查询串。JSON 请求体必须有 codes 数组，1 到 5000 项，每项六位数字字符串；5000 项约 45 KiB，保留 64 KiB 整包限制。客户端先从本机或认证后的 watchlist 获取列表。不要使用 GET 的 codes 参数传用户清单。此接口只查公开标的，不接受用户标识或跨账号查询。仅在单次请求中使用代码集合，排序去重并绑定 PostgreSQL 数组参数，不存表、不写应用日志，请求失败不回显输入。响应 private, no-store，server 统一 no-store，Pages 同源转发使用 no-store。运维需确保链路跟踪、访问日志、错误样本和 PostgreSQL 参数日志不收录请求体及绑定值。

可选字段为 page、size、sort、order、search、fund_type、premium_min、premium_max、amount_min、amount_max、turnover_min、show_suspended、show_unpurchasable、show_missing_premium。与 GET 列表共用筛选、全局排序、KPI 和分页逻辑。页上限 100。超限或非法参数返回 422，整包超限 413，缺 JSON 媒体类型 415。空自选无需请求，超 5000 项显式提示，不能截断后显示全局统计。

## PostgreSQL 14 及以上的旧模型兼容

| 范围 | 字段与读法 |
| --- | --- |
| 分类与快照 | fund_category 与 fund_snapshot 按 code 相交。没有快照的分类成员单列计数，不由此推断退市。双归属在两个板块各计一次。 |
| 快照字段 | is_suspended 为 boolean，suspension_status、purchase_status 为 varchar(20)，float_share 为 numeric(16,2)。可选字段通过 pg_attribute 检查。申购状态未知时保留。 |
| 日线与费用 | nav_date 为 date，fetched_at 为 timestamptz。日线有独立 suspension_status。净值日期缺失、滞后分别记录，估算不能回填确认值。缺费率与实际零费率分别处理。 |
| 持仓与估算 | report_date 为空时保留持仓。不能用 quarter、旧映射或抓取时间补报告日。时间字段 snapshot_time 为 timestamptz，切片需匹配独立凭据。 |
| 采集与权限 | 静态库无法恢复旧报价缓存。ingest_point、ingest_health、ingest_task 由采集模块维护，健康汇总另需授权。另查 asset_daily 分区、默认分区和唯一索引。 |

估算凭据 fund_est_evidence 只允许受控采集进程随新切片插入。保存来源、季末、持仓、版本、输入和整行副本。fund_est_verified 按三列主键和完整内容核对，时间戳按实际瞬间比较。接口角色只读该视图，缺视图或缺权限时关闭估算。首片和后续切片均来自该视图。还要求非空持仓，报告日距估算日 0 至 200 天，并排除海外风险。报告日期后补不使无证旧切片可见。旧映射日期分类只读脚本为 reconcile_mapping_dates.sql。

最小预检只运行 reconcile.sql 到第一个 ROLLBACK，查看版本、只读状态、可见关系、表级 SELECT、写权限与唯一索引数。另核对列权限、索引列顺序和执行计划。只读角色应无 DML。参见 [隔离收盘演练](CLOSING.md)。


## 列表性能复验

在完整工作区、专用本机合成库执行。默认 2200 只，环境变量 MARKET_SAMPLE_SIZE 可设 200–4000。复用合成基线再补齐 LOF。测试每组预热三次，串行轮转三十次，分别测量按溢价降序前两页、代码搜索、详情和 180 个代码集合。输出单位微秒，依次为端到端路由响应、主查询含返回解码、逐行计算、剩余开销的 p50/p95，各列单独排序。路由不经过网络与浏览器。只在测试事务内对合成表运行 ANALYZE，最后回滚。EXPLAIN EXECUTE 使用实际热请求准备语句，不能用常量改写的 SQL 代替其计划。

~~~powershell
cargo test --offline --locked -p jkc-market --lib perf::routing -- --ignored --nocapture
~~~

总数和 KPI 在同一次聚合里覆盖全部匹配行。筛选和稳定排序先于分页。实时成交、停牌、估算排序用到的切片、基金规模排序用到的规模都在分页前读取。普通排序的估算、费率时间和资料仅在当前页补齐，使用同一条 SQL 的快照。空页仍返回全局统计，不缓存行情或查询失败结果。


## 详情收益输入

GET /api/v1/funds/{code} 额外返回 data.profit_premium_rate，带符号的百分数，最多四位小数。与同一行情时点 /profit 共用计算。实时价格有效时按确认净值重算，其他情况直接使用收盘快照四位溢价。缺正收盘、缺正确认净值或无法确定溢价时返回 null。premium_rate 仍用于两位显示。停牌、费率无效或利润不足时即便有溢价也不能推断交易可用。普通列表不增加此字段。

以 0.1234% 的合成溢价为例，本金 1000 元、申购费率为零、最低佣金 5 元时默认测算不可用。若佣金和最低佣金均为零，同一溢价输入得到 1.23 元。前端可以从详情读取原始输入，在本机调整成本，不必再发送零佣金请求。正值对应申购后卖出，负值对应买入后赎回。purchase_fee_rate 和 redemption_fee_rate 是百分数，purchase_limit 为元。/profit 有效时 breakdown.premium_rate 或 breakdown.discount_rate 为非负绝对值。

## 旧公开列表离线影子比对

独立程序 public_shadow 只消费匿名公开列表正文。不要提供请求头、会话、账号、自选、私密日志或任何非公开数据。没有网络或数据库操作，不读配置或文件，不保存输入。只输出固定字段的汇总，未知行字段在反序列化时跳过。先运行纯合成回归。

~~~sh
cargo test --locked --offline -p jkc-market --example public_shadow
cargo build --release --locked --offline -p jkc-market --example public_shadow
~~~

标准输入依次为 ETF、LOF 两个旧响应，以空白分隔，也可传一个对象，其 etf、lof 分别为两个响应。让已获准的本地匿名正文提供程序把两份正文直接传给下列命令。每组均为同一组参数 page=1、size=3000、sort=premium_rate、order=desc，filter_mode 分别为 etf 和 lof。该上限仅适用旧公开接口。两组名称由提供方保证，不能从行的 category 推断板块或证明成员齐全。

~~~sh
target/release/examples/public_shadow --stdin
~~~

- 总输入最多 12 MiB。每组须为 code=0、非空 data 数组及 meta，单页涵盖 total，最多 3000 个唯一六位代码。仅接受 closing，拒绝实时覆盖。要求有 page、size、total、total_pages、data_type、latest_trading_date、data_timestamp 和 realtime_available。列表项须有 code、is_suspended 及允许 null 的 close、price、nav、premium_rate、purchase_status、can_purchase、trade_date、nav_date。
- 退出 0 仅表示完成公开字段投影，绝不表示全量一致。退出 2 表示输入不满足契约。退出 3 表示公开投影有差异或批次不齐，查看 status 和分项。交易日不同、响应生成时差超过五分钟或跨板同代码的核心行情不一致记为 batch_drift。时间门槛只用于识别明显漂移。两份 HTTP 响应不存在共享事务保证。遇拒绝或漂移不要自动重试。
- counts 里的 missing_premium、suspended、purchase_blocked 可能重叠，hidden_* 按缺溢价、停牌、暂停申购依次扣除。legacy_visible 以旧 can_purchase 为准，projected_visible 按新筛选规则从同一组公开输入推导。未知申购状态与零溢价保留。旧列表若超出旧客户端容量，不能恢复原成交额首屏。
- same_price_comparison 只用 price 与 close 相同、收盘及确认净值为正的可比行，按行情模块的二位展示函数复算。partial 或 unavailable 表示覆盖不足。global_display_increases 和 global_priced_after_null 核对整组返回顺序。global_projection 和 order 分别对全组可比行、双方均可见的可比行，按重新计算的四位溢价降序、同分代码升序进行全局排序，统计名次、跨页及首 50 项变化。原四位数据库排序值可能与重算值不同，并列和名次差异只作定位线索。不可验证项列入 unverified。
- 费用字段按未公开、显式空值、负数、有效数值分组。fetched_at 缺失不能推出费率是否存在。交易日和净值日独立，最新非空净值日也可能晚于最后有效收盘。该工具不复原基础表，不验证同库一致性，不用于恢复或发布。
