# 收盘行情的本机隔离演练

closing_bridge 是独立 Rust 示例。它在同一台 Linux 主机的两个 PostgreSQL 14+ 实例之间传送公开收盘数据。无网络采集、无文件中转、无定时器、无正式服务切换。无参数时退出。只先用合成数据验证。

## 合成回归

从工作区根目录运行。使用已准备好的本机专用测试库 jkc_market，回环端口 55432，postgres 本机测试角色。不要把这个测试端点转发到其他机器。源数据仅在连接私有临时表中创建。目标在同库第二个连接的新 schema 中执行，全程回滚。测试不要求真实库、凭据或外部数据。

~~~sh
cargo test --offline --locked -p jkc-market --example closing_bridge -- --ignored --nocapture
cargo test --offline --locked -p jkc-market -- --include-ignored
~~~

合成样本为 2200 只，两个板块存在重叠，另有分类无快照、窗口外最后收盘、缺费率、缺溢价、停牌、暂停申购和非目标分类。7 日窗口应有 15387 行日线，LOF 的 500 个快照中可见 495 个。强制修改一只快照的价格后必须拒绝。测试不验证系统 peer、授权、线上延迟或实际数据分布。

## 只读源和空白目标

由管理员事先准备两个独立低权限角色和经审批的本机 peer 映射，限定系统任务身份、数据库和角色。不得使用应用账号。仅允许可信服务端拥有的 Unix socket 和受保护父目录。核实 HBA 第一条匹配规则使用 peer，其他方式不作为回退。清除 PG 前缀变量和 DATABASE_URL。程序不读取口令文件，不修改 HBA、角色或权限。两库均使用 UTF8。源、目标各一个连接。

- 源端目录只接受 /run/postgresql 或 /var/run/postgresql。角色 jkc_close_reader 需要 CONNECT、public 的 USAGE，以及下面五个关系指定列的 SELECT。关系仅接受普通表、分区表或物化视图。源事务为 REPEATABLE READ READ ONLY，row_security=off 使需要策略过滤的查询报错。源角色禁写、禁止创建对象及继承额外权限。检查角色成员、PUBLIC 默认授权和 schema 创建权限，尤其是 PG14。不要授予文件、复制、函数提权或绕过 RLS 的能力。
- 目标固定为 /run/jkc-close-stage 的 55441 端口、专库 jkc_market_stage、角色和空 schema 均为 jkc_close_stage。需要 CONNECT 和该 schema 的 USAGE、CREATE，目标角色自行创建对象并持有物化视图以便刷新。使用前检查无其他可写者和不必要的默认读权限。无须库级 CREATE、超级用户、扩展或跨库连接权限。该 schema 必须与在线应用隔离。程序不会创建库或 schema，也不会覆盖现有表。
- 先在合成库核查所选字段的类型、实际索引和执行计划。fund_daily 应有 (code,trade_date) 及日期索引，fund_snapshot 按 code 唯一，分类和费用按代码可查。限制在低峰单次执行，避开源库刷新和 DDL。普通 SELECT 仍有 AccessShareLock。锁等待上限 500 ms，单语句 4 秒，空闲事务 12 秒，整轮 40 秒，关闭并行查询与 JIT。目标仅刷新本次新建的物化视图。超时或权限不足时停止。

## 白名单

源端使用显式 SELECT 和 COPY TO STDOUT。列名以 examples/closing_bridge.rs 内的常量为准，禁止扩成整行读取。目标用对应的 COPY FROM STDIN，保留 numeric 和 NULL 的文本精度。传输上限 48 MiB，缓冲约 64 KiB。

| 表 | SELECT 列 |
| --- | --- |
| fund_category | code, category |
| fund_info | code, name, fund_type, index_code, market, aum, listing_date, redeem_days, qdii_quota_status |
| fund_fee | code, purchase_fee_rate, redemption_fee_rate, purchase_limit, purchase_status, redeem_status, fetched_at |
| fund_snapshot | code, name, fund_type, market, trade_date, close, nav, premium_rate, turnover_rate, change_pct, amount, volume, float_share, suspension_status, is_suspended, aum, purchase_status |
| fund_daily | code, trade_date, open, high, low, close, volume, amount, nav, nav_date, suspension_status, nav_type, float_share, total_share, premium_rate, turnover_rate, change_pct |

仅允许已核实为公开行情的列。预先确认名称、状态等自由文本没有混入私密内容，程序不会对自由文本做语义识别。无用户表、持仓、估值、凭据、内部批次号、日志或原始供应商返回。COPY 行不会打印。目标默认创建时间表示导入时间。按最小化日志原则配置两端服务，避免错误行内容被记录。

## 执行和验收

Linux 下先编译，示例源库为专用合成库。参数顺序为模式、源 socket 目录、源端口、源库名和自然日数。

~~~sh
cargo build --release --locked --offline -p jkc-market --example closing_bridge
target/release/examples/closing_bridge --dry-run /run/postgresql 55440 synthetic_market 7
~~~

1. 先运行 --dry-run，源、目标都回滚。只在另行批准的空白隔离目标上才可显式改成 --keep-stage，提交前仍重新核对。无自动重试。进程中断或提交确认丢失时先检查目标 schema，不能认定已回滚。
2. 只迁移 ETF、LOF 与快照交集。无快照的分类数另报，双归属不合并统计。上限为 4000 只、8000 条归属、128000 条日线。以源快照最大交易日为终点，取 1–31 个自然日，并保留窗口前仍为最后收盘的单行。缺日期与滞后单列，核对实际日历，不能用窗口终点当作每只基金日期。
3. 目标从基础表重建快照。与源端所选全部快照列双向 EXCEPT，一项不符即拒绝。非空净值必须标记 confirmed、为正且净值日不得晚于交易日。两板块必须均有记录。对照 reconcile.sql 的分类交集、缺溢价、停牌、暂停申购及可见数。缺申购状态保留，零溢价保留。旧客户端首屏截断与实时覆盖需单独解释。还要复核缺费率、净值日缺失、滞后及覆盖范围，未通过人工核对前不得使用。
4. 已提交的隔离副本无服务流量。若需弃用，保持原服务不变，由管理员按保留策略回收专用目标。不得在源端执行清理。仅提供有限历史，不能证明完整日线连续性、历史三日均值或最新非空净值日齐全。尚无交易日历、实时价格、资产、持仓和估算。候选数据需要独立验收，不自动激活。

覆盖统计中 no_fee_row 是缺整行，missing_fee 包含缺整行和已有行但申购费率为空。missing_close_day 统计缺交易日，stale_close 包含缺日期及交易日滞后。嵌套指标不能相加。合成测试同时覆盖没有任何日线和有日线但 close 全空的基金，均保留基础资料及空收盘快照。
