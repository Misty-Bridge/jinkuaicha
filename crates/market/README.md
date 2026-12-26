# jkc-market

只读行情服务。02 的 server 合并 router(Option<PgPool>)，无数据库时有效查询返回 503。with_feed 接受线程安全的回调，每次请求只读同一份 Feed。上游负责交易日历、缓存时效、切片来源与交易状态，默认 router 直接读取 07 的 ingest_point 与 fund_est_nav，不依赖进程内注入。with_feed 为独立替换模式，调用方应提供实际估算时间。模块不发起外部采集，不运行迁移。

## 数据库

schema.sql 仅供空白隔离库建表。依据 backend-v2/migration.py 与 migrate_est_nav.sql，包含 fund_daily.suspension_status 和 fund_est_nav.snapshot_time。已有库请核对模型、权限、交易日历、视图刷新与索引，不要直接执行。要求 fund_snapshot 每代码唯一，fund_daily 主键 (code, trade_date)，fund_est_nav 主键 (code,trade_date,snapshot_time)。可选列走 pg_attribute 白名单。非空最新收盘日、最近非空净值日期和最近三条日线分别取值，不能混成一次非空过滤。

## 读取口径

- GET /api/v1/funds。page 从 1 开始，size 默认 50、范围 1 到 100，超限 422。search 按名称或代码 LIKE，保留旧通配符。fund_type 精确匹配，filter_mode=lof 或 etf 走多归属分类。codes 支持逗号分隔至多 100 个公开代码。watchlist 未接认证，拒绝并返回 401。
- premium_min、premium_max、turnover_min、amount_max 和 meta.kpi 以快照为准。amount_min 取昨日和实时成交额较大者，show_suspended=false 排除停牌。排序默认 amount desc，其他字段见 lib.rs 的 SORT。空值末尾，同分代码升序。数据库先统计全部候选，再取当前页，空页仍有统计。估算排序使用注入估算和可用最新价格。普通溢价筛选和排序按四位快照，展示按确认净值重算两位。
- /batch?codes= 至多 50 个，/rankings 首 50。/{code} 增补费用和持仓，/{code}/holdings 兼容 pct 和 weight。/{code}/chart?days=30 最近 1 到 365 行升序。/{code}/est_nav 和列表使用同一切片资格条件，缺失返回 null。没有外部资产报价时不补持仓涨跌。
- /{code}/profit 预计收益沿用原算法，commission_rate 万分数默认 1.5，最多四位小数。commission_min 默认 5 元，max_capital 默认 1000 元，金额最多两位小数。普通十进制入参，整数分与四位费率定点计算，最终半偶舍入。缺申购费按零，缺赎回费按 1.5%。暂停申购同时识别 suspended 和中文状态。结果仅为规则测算。
- GET /api/v1/assets 支持 page、size、search、asset_type。/{code}、/{code}/chart、/{code}/funds 返回详情、按日行情、分页关联报告。
- data_timestamp 是 UTC 响应生成时间。trade_date 为收盘日，nav_date 为实际净值日。历史估算仅使用首片基准未变且北京时间 15:10:00 以内最后一片，无窗口内记录取首片并保留真实时间。缺切片表或时间列时图表仅返回日线与空估算。仅同日正净值计算误差。估算和溢价兼容旧 Python 二进制浮点及半偶舍入，不能用 PostgreSQL round(numeric) 或 JS Math.round 直接代替。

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

07 可用其独立回放测试核对 599991 的收盘价 1.1、确认净值 1、溢价 10%、100 手、11000 元及换手 2%。跨会话库不共享写权限。

## 实时数据与通知

默认 router 对照 trade_calendar 只读中国当日交易记录。价格源为 ingest_point 的 qt 行，observed 是北京时间。估算源为 fund_est_nav 的 snapshot_time（带时区），限基准等于快照及当日首片、估算有意义。两者都要求非未来、同一上海日期且未满 360 秒。价格失效退到收盘价，price_source 从 qt 变为 snapshot，price_time 为空，收盘日期见 trade_date。完全缺价显示 missing。估算过期时 est_nav、est_source 和时间为空，历史图表另遵守收盘规则。列表的 realtime_available 表示当前页至少有一条有效报价。查询依赖表不存在或缺只读权限时不把历史值冒充实时。

- GET /api/v1/data/fund/{code}、/api/v1/data/asset/{code}、/api/v1/data/batch?codes=1,2 延续公开只读授权。fields 逗号分隔，返回 trade_date，非法或缺少的列列入 ignored_fields。from_date、to_date 默认为上海今天往前 60 天至今天，闭区间，逆序交换，未来截到今天。page 默认 1，limit 默认 60，最大 100，批量最多 20 个基金且总行数受分页约束。
- GET /api/v1/stream 为公共 SSE。每路由实例最多 32 条连接，超限 429。ready 后每十秒一次 heartbeat 或 market，至多 12 帧，建议五秒后重连。所有连接共用十秒检测缓存，仅通知刷新，不承诺逐笔送达。检测快照行数、最新交易日、价格净值及成交额合计、有效报价和切片计数与时间总和，合计相消可能漏报。页面加载及重连后应重查当前页。
