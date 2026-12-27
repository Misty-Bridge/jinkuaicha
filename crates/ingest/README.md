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
- 文件输入每五分钟检查当前时间片，启动检查当前片以及已启用范围内当日到期的昨日归档。日历缺失拒绝。交易日按旧调度全天处理 qt，含午间和盘后。每天偶数整点取 lsjz 首条，交易日 20:30 取腾讯未复权 day 最近十条，次自然日 08:30 独立处理昨日归档。休市日不解析实时。归档优先日线 OHLC 及可核对的真实成交额，缺日线才用 15 点起的同日行情。文件输入只接受 day。无历史自动扩窗。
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
| quote | qt.gtimg.cn，交易日每五分钟 | 单批最多 50，GBK。正手数 trading，零手数 unknown，缺报保旧。盘中超过或等于 360 秒拒收，午间和盘后按源时间保留，04 自行按 360 秒失效。 |
| nav | api.fund.eastmoney.com/f10/lsjz，每日偶数整点 | pageSize=5 只用首条，按实际日期归位。超过 14 个自然日或早于库内最新日期拒收。申赎状态使用 SGZT/SHZT。 |
| bar | web.ifzq.gtimg.cn，交易日 20:30 | 仅请求近 10 条，优先 day，缺失时沿用旧版 qfqday，最后一条须为当天。无 AkShare 或其他降级源。选择 quote 或 bar 后次日 08:30 执行自然昨日归档。 |
| info | fundf10.eastmoney.com/jbgk，工作日 09:00 | 更新已有名单的名称、类型、跟踪标的、规模（亿元）、成立日期。不自动扩充代码表。 |
| fee | fundf10.eastmoney.com/jjfl，工作日 09:00 | 原申购费率、首档赎回费率、限额（元）。无完整分档，申赎状态由净值任务维护。 |
| holdings | fundf10.eastmoney.com/FundArchivesDatas，周六 08:00 | 解析本季度第一张表前十持仓，保存 fund_holdings。只接受六位数字、有效权重与季度，超过 200 天拒收。没有海外代码转换或反写全局资产表。 |
| estimate | 腾讯 qt 当日 A 股与沪深指数报价 | 只读取所选基金前十持仓及 50 项旧版沪深指数名称映射，单次去重后最多 50 个标的，超限拒绝。复用 04 math::estimate。缺报价、陈旧、净值基准变更或无有效变化不发布，不用沪深 300 强行代替未知指数。09:25 至 15:10 每五分钟，之后 15:15、16 至 22 整点尝试切片。盘后价格过期拒收，无全天 Redis 刷新。 |

ingest_health 记录每个 job 和 scope 的最新 slot、status、checked_at。状态包括 running、ok、blocked、transport_error、stale、invalid、database_error、timeout；slot 总状态另有 calendar_missing、failed。只有 ingest_task 行表示任务已提交。工作进程意外中止或数据库不可达时健康记录可能滞后，巡检应同时检查时钟。无生产凭据、样本、URL 参数或返回体写入状态表。

开发测试使用 cfg(test) 强制仅回环的 Axum 模拟服务，测试中不开放任何供应商。cargo test --locked --offline -p jkc-ingest -- --include-ignored 需要 02 的本机隔离 PG 与已缓存依赖。mock::http_to_postgres 为每次执行创建独立临时 schema，成功后只释放该 schema。

## 01 单批维护手册

不注册服务或计划任务。仅接收合成数据或经授权的脱敏公开格式文件，不读取环境中的生产数据库 URL。命令指向已编译的 jkc-ingest。所有文件限 UTF-8、常规非符号链接、1 MiB，示例见 batch.sample.json。

1. 执行 jkc-ingest --check-batch batch.sample.json。只做内存格式、上限、标的与字段校验，不访问数据库、供应商或文件所指向的地址。只有 apply 阶段校验已有数据冲突。
2. 推荐验收命令为 cargo test --offline --locked -p jkc-ingest --lib isolated_maintenance -- --ignored。在 02 的隔离库创建独立测试 schema，包含故意冲突、事务回滚、重复补录、旧映射、境外拒绝和失败回放。测试成功时只清理本次创建的临时 schema。
3. 仅在已准备好 04 空库表和 07 schema.sql 的专用隔离库执行 jkc-ingest --apply-batch FILE。地址固定为 127.0.0.1:55432/jkc_ingest，SQL 事务再次核对库名、地址与端口，不支持通过参数更改。正式库和真实账号绝不能作为目标。单进程、单连接、无 SQL 并行、work_mem 4 MiB（每个排序或哈希操作）、锁等候 1 秒、语句 10 秒、批次 30 秒。整批持有事务级咨询锁 707；按日历、名单、持仓、历史顺序写入。仅影响价格或名单时刷新一次物化视图，并发刷新允许普通查询继续读取先前已提交的快照。任一项冲突或超时则该事务不提交。退出码 0 代表提交成功，committed_changes 为数据变动行数，不含视图和调度台账。
4. Ctrl+C 或 Unix SIGTERM 可停止。未提交的事务由 SQLx 回滚，若信号与 COMMIT 同时发生，须重跑完全相同的输入核对，不能因进程被打断就推断未提交。重复补缺不多写。不要在其他验收进程正使用该库时写入不同的基金名单。
5. jkc-ingest --recover-slot FILE 仅修复过去 24 小时内、精确匹配 ingest_failure(job,scope,slot) 的一个失败任务，不扫描供应商或批量补跑。输入为 JSON 对象，job 取 quote、nav、bar 或 archive，codes 是原有代码数组，frame 是原始时间片对象，格式见 synthetic.json 的单个元素。归档使用北京时间 08:30:00、数据数组为空。日历与原任务规则再次验证，已有成功回执则跳过。成功回执、写入和 resolved_at 同一事务。明细历史冲突或超过恢复窗口应按授权批次补缺。未触发、无记录的任务不会推断成失败。估值及 F10 的失败只记状态，不支持历史复算。

### 维护输入与范围

- as_of 取样本截至日。calendar 是不缺日的升序自然日序列，最多 366 天，周末不可设开市，完整年度校验开市数 200 至 260。可包含未来公告，已有日期不自动改写，禁止据工作日规则填假日。
- listings 为标准化增量，最多 50 个沪深场内代码，指定 code、name，可选 category、fund_type。授权深市分类支持 LOF、ETF、不动产基金，沪市已有资料按名称 LOF、REIT、ETF 优先，其次代码段。已知货币基金、场外代码或冲突整批拒绝。不猜测退市，不覆盖已有精确名称和类别。fund_code_list 更新最后见到日期，fund_category 为采集范围，fund_info 提供首页名称。已有多重分类保留。未授权时不调用交易所名单接口、东财 push2 或代码段扫描。
- portfolios 是按 fund_code、report_date 分组的完整旧持仓快照，每份最多十项，映射到 asset_master 和 fund_asset_map，weight 为百分数。映射仅作风险检查。最新映射晚于可信报告日、同季度成分或权重冲突时停止估算。映射日期不允许填补报告日。缺少海外行情时，QDII、境外市场、未支持的指数、市场与代码不符、冲突映射均停止发布，状态为 unsupported_asset 或 invalid。不以沪深指数代替境外报价。单个标的不支持会阻止该组估值发布，建议按资产市场分开名单。
- history 为已确认日线，最多 500 条，使用元、手、百分数和实际 nav_date。只对显式开市且已归类的基金补缺；拒绝不一致的 OHLC、成交额、交易量、同日净值与未来净值。允许以实际同日净值替换日期更早的沿用值。收益率按同批与库内较新的可用前收计算，不批量重写其他日期。整个批次跨表最多 50 只基金。
- 旧公开格式可直接作为 listings 的单项。深市只选 sys_key、jjlb、jjjcurl，提供已解码的 code、name 参数；沪市只选 f12、f14，按旧名单契约限 501/502/506 及 508 段。嵌入链接只解析字符串，不访问网络。沪市 ETF 需单独获授权的标准化清单。文件任务缺失或时点不合也会记入 ingest_failure。无自动批量追补。

## PG14 peer 整轮单次发布

供 01 在独立候选环境复核。此入口只接收已获授权的本地输入，不读取 HTTP 模式配置、不自动联系供应商、不启动调度或后台服务。现有 --serve 的远程数据库校验仍为 VerifyFull，没有把它改成可降级的明文连接。

### 部署前提

1. 仅 Linux PG14，固定私有 socket 目录 /run/jkc-identity、编号 55439，数据库 jkc_market。操作系统和 PG 登录角色必须同名 jkc_ingest。只允许 HBA 中该专库与该账号对应的 local peer，不能沿用用户应用或迁移账号。由 01 核验目录、socket 所有者与权限、HBA 匹配及拒绝路径。客户端不自行修改认证文件，不接受连接串、备用地址或 PG* 变量。管理员应在启动前清空数据库环境设置并禁止 TCP。客户端能确认 Unix 连接与同名账号，实际 peer 规则仍要在集群侧检查。
2. 管理员独立配置专库，剥离 PUBLIC 的 CONNECT、TEMP 及 public 建表权限，仅给写入角色 CONNECT、public USAGE 及 socket 所需系统组权限。角色 NOINHERIT、无其它 PG 角色成员关系、无对象所有权、无建库建角色及管理权限，CONNECTION LIMIT 1。行情读者是另一个只读账号，库内不应有用户或旧业务表。不要给应用账号临时提权。
3. 由审核过的 NOLOGIN、非超级用户 DDL 所有者在专库准备 04 的市场表和视图、07 的 schema.sql 与 peer.sql。最后一个脚本要求当前角色拥有 fund_snapshot 且具有在专库建 schema 的权限。PG14 由该角色持有受限刷新函数，固定视图，固定 search_path，PUBLIC 不得执行。jkc_ingest 只能维护 ingest_point、fund_daily、fund_fee、追加整轮回执、执行该刷新函数，名单和日历只读。授权 SQL 只适用于干净专库，不会自动清掉已有越权 ACL。部署前检查运行角色不能访问身份或旧库，不能拥有临时对象权限。不得在旧实例运行。
4. 开关为 JKC_INGEST_PEER=1 且计划 enabled=true，命令 jkc-ingest --peer-once PLAN。下例禁用，仅说明文件格式。

~~~json
{
  "enabled": false,
  "job": "nav",
  "slot": "2026-06-12T22:00:00",
  "expected_count": 2176,
  "inbox": "/srv/jkc-market/approved"
}
~~~

slot 为上海本地时间，必须是精确的五分钟边界。用实际日历和名单生成本次计划，禁止照抄样例日期。expected_count 必须与 fund_info 和 fund_category 联查的 LOF、ETF 非货币基金去重数一致，范围 1 至 8192。计划仅限普通文件，最大 16 KiB。目录应由上游只读交付，worker 不得修改输入。按代码升序，每 50 只一组，最后一组可少于 50。命名为 YYYYMMDDHHmm-任务名-四位组号.json，组号从 0000 开始，单文件最大 1 MiB。内容为 synthetic.json 的单个时间片对象。各片的 at 带时区偏移且须在本片内，原始代码必须与名单分组逐项对应。若来源与输入口径发生变化需重新对账。

| 计划 job | 文件任务名 | 旧时点及接收条件 |
| --- | --- | --- |
| quote | qt | 交易日每五分钟，片龄小于 300 秒，源行情年龄小于 360 秒。午休及盘后无新报价时不得伪造新时间。 |
| nav | lsjz | 每天偶数整点，片龄小于两小时，仅取每只第一条有效确认净值。过旧或回退整轮拒绝。 |
| bar | day | 交易日 20:30 起两小时内，已解码的 day 仅取当日行。历史修复独立审核。 |
| archive | 无 | 自然次日 08:30 起两小时内，昨日历明确交易且有日线或当日收盘来源、可用净值才提交。无需 inbox。 |

### 原子性与容量

单个进程单连接，串行处理输入，先完成全量覆盖校验，再进入 REPEATABLE READ 事务，获取咨询锁 707，重新核对名单。每 50 条一次参数化写入，所有组、净值归位、必要的物化视图刷新和整轮回执 jkc_publish.rounds 一起提交。任意一组冲突导致全部回滚。实时价格直接由 ingest_point 消费，净值与归档刷新 fund_snapshot。相同 job 和 slot 一次发布，重复执行不覆盖。每条语句 20 秒、锁等待 1 秒、事务空闲 15 秒、work_mem 每操作 4 MiB、无并行查询、总预算 60 秒。PgConnection 从名单查询前持有至事务结束，elapsed_ms 含连接建立和关闭。并发刷新期间普通查询读取上次已提交快照，需在目标库评估刷新成本及提交后读延迟。Ctrl+C 或 SIGTERM 可退出。若中断点接近 COMMIT，只按专库回执核验；同一时间片材料必须保持不变。

本机合成测试命令为 cargo test --offline --locked -p jkc-ingest --lib peer::tests -- --include-ignored --nocapture。PG17 测试需要 02 隔离回环库中没有同名 jkc_publish schema，测试成功后仅释放自己创建的命名空间。另已在本机 Linux 独立 PG14.25、tmpfs、仅 peer、fsync=on 实跑 release，2200 只和 2176 只各 44 组。最后一只发生时间冲突时旧快照完整、回执零，正常发布后同片重放无变化。结果与资源数字见工作根 07.md。上述为合成库测试，不包含真实供应商、网络、生产历史表及业务并发。

### 不能直接开放的作业

- 这里的 2176 是旧基线。实际应先核对名单、货币基金过滤、多归属、日历完整度以及供应商原始覆盖。旧版每周一 08:30 的深沪发现、退市清理及日历延伸需独立授权资料，本入口不会扫描市场。
- 腾讯 qt 的理论分组数是 44。逐只 lsjz、日线、F10 等按现有单任务 250 毫秒间隔，2176 只仅相邻请求间隔约 544 秒，还不含网络耗时。不能把该负载塞入 60 秒发布事务，也不能据合成耗时提高并发。当前没有获准的全量输入交付与真实服务限额验收。HTTP 入口与 peer 入口严格分离，未授权时不得启用或通过其他来源替代。
- 工作日 09:00 资料与费率、周六 08:00 持仓、09:25 至 23:00 的估值和 16:00 收盘估算归档均未在 peer 入口开放。缺境外报价、未知标的、旧报告、历史日线与估值切片不足时不得推断可靠估值。不得以新时间重放旧报价。未配置主机定时器、供应商访问、生产库、报警或线上写入。

## 持仓来源和任务检查

- 新库先准备 04 市场表，再由 DDL 所有者应用本目录 schema.sql。已有隔离新库也要重新应用。该脚本不自动认领旧持仓。--serve 的 holdings 任务需要读写 ingest_holding_evidence，estimate 只需读该表。不要向 peer 入口扩大授权。
- F10 首张表前必须同时有唯一季度和明确的持仓截止日或报告日期，两者对应同一实际季末，日期不晚于当日且最多 200 天。只写同一事务核对过的 fund_holdings 与 f10_dated 凭据。旧季度换算、映射日期、公告日或程序当日都不能作为凭据。若合法页面没有精确日期，保持旧值并报错。当前未验证线上页面能否满足要求。
- 官方原报告人工核验可由受控导入流程在同一事务写入持仓和 official_statement 凭据，含同一代码、季度、精确日期、完整前十持仓 JSON，并在变更时递增 revision。需另行保存原件和审核依据。目前没有自动导入或审批入口。不得用旧表自证。当前凭据不追认任何历史估值切片。新估算还须满足支持市场、完整报价、权重一致和净值时效等检查。unverified_holdings 表示缺少可信报告或发现更新的可疑映射。
- 按需只读查询 ingest_watch 看最近任务及数据可见数量，ingest_freshness 看北京时间、交易日状态和近 360 秒行情与估值候选数，ingest_retention_inventory 看任务及失败记录数量和最早时间。冷启动也返回一行新鲜度。结合实际运行时段、启用任务和消费端过滤判断，收盘后零值可能正常。统计不能证明历史切片来源。没有自动抓取、报警或删除动作。
- --serve 中断后尽力在 3 秒内标记运行中的任务，再给关闭连接池 3 秒。提交回执优先，重试成功关闭对应失败记录。数据库失联或强杀时可能留有 running，超过 90 秒的监视结果标作 stalled。恢复前核对同一任务、代码范围和时点的回执，禁止用新时刻重送旧行情。

## 第七轮 · 估值切片与专库分片采集

04 的 market/schema.sql 新增 fund_est_evidence 和 fund_est_verified。先准备该契约再应用本目录 schema.sql 和 peer.sql。旧库不得套用这些脚本。--serve 估值需要读 fund_est_verified、向 fund_est_evidence 写入所需的 INSERT 及对 fund_est_nav 的 INSERT/SELECT，禁止以 UPDATE 追加旧凭据。peer 入口继续不做估值。

估算仅将新 INSERT RETURNING 的整行切片写入凭据，持仓来源、季度、日期、持仓 JSON、修订号与估值同事务。inputs 中 base、pairs、index_change 依次传给 jkc_market::math::estimate。weights 和 index 保存对应行情标识，observed_beijing 保存逐项观测时间，nav_date 标记基准净值日期，model 标记计算版本。复验时还需核对贡献、覆盖率、持仓及同一主键的完整 slice。凭据是受控写入记录，不是供应商签章。旧切片补持仓、补报告日均不能生成切片凭据。消费端和采集新鲜度检查统一使用 04 的 fund_est_verified。

### 仅在另行获准后使用 --peer-fetch

一次进程只处理一份计划。必须在既有专用 peer 环境显式开启 JKC_INGEST_ENABLED、JKC_INGEST_PEER、JKC_INGEST_HTTP 三个开关，值均为 1。无守护、无自动排期、无自建库、无任意 URL，--peer-once 仍仅读文件。输入形状如下，历史时间故意失效。

    {"plan":{"enabled":true,"job":"quote","slot":"2026-06-12T10:00:00","expected_count":2176},"request_timeout_secs":5,"retries":1}

部署方先核对独立库清单数量及有效日历。所有时刻为北京时间。quote 和 bar 必须开市日，nav 沿用偶数整点且日历必须有记录。每轮名单重读两次，单连接，采集期间没有发布事务。单请求 1–15 秒，串行，仅传输错误或无 Retry-After 的服务端错误可原请求重试 0–2 次，退避 5/10 秒。拒绝、重定向、Retry-After 会终止本轮并记录 blocked，后续同任务被拦下，须由运维按供应商条件复核，不得重启绕过。强杀遗留 running 也须核对。相同时点不会重发。缺席、重复、错误交易所、无效值、过期、全量名单不符都停止发布，暂存仅在内存，失败后下一合法时点重采。当前零量及缺报价都不能单独证明停牌。停牌长期缺席会持续拦住整轮，需独立授权状态源后再设计豁免。

| 任务 | 源与单次范围 | 允许的外部单次计划 | 从计划时点起的总预算 |
|---|---|---|---|
| quote | 腾讯 qt，50 只一组，组间 1 秒 | 09:30–11:30 和 13:00–15:00 每五分钟边界 | 270 秒，提交前每只严格小于 360 秒 |
| nav | 东方财富 lsjz，逐只，间隔 250 ms | 00、02、04、06、16、18、22 整点 | 3300 秒 |
| nav | 同上 | 08、12、20 整点 | 1500 秒，给归档、开市、日线留间隔 |
| bar | 腾讯 fqkline，逐只，间隔 250 ms，仅当天 | 20:30 | 5100 秒，21:55 前结束 |

10、14 时净值与盘中行情争用唯一连接，当前入口不接收这两个时点。08:30 归档仍用 --peer-once。先取全量，再一次事务以 50 为组写入，复核日历和名单，必要时仅刷新一次快照。发布最多 60 秒且不超过本轮剩余窗口。净值和日线请求返回时间存 received_at，逻辑时点单独用于去重。2176 只行情共 44 批，间隔至少 43 秒。净值和日线各需 2176 次，至少等待 543.75 秒。若预留 60 秒发布、无重试和其他开销，平均单次响应上限分别约为 3.80 秒、1.24 秒、0.41 秒、2.07 秒。超出即无法保证全量，不能以提并发、借下一时段、换源或省略缺失代码解决。

### 只读运维和回退

- ingest_failure_streak 按任务及范围计自最近成功后的失败时点，三次及以上 needs_attention。重试不重复计数，running 不计入连续失败次数，但超时 running 及 blocked 会立即标记 needs_attention。ingest_download_inventory 汇总最早、最新、请求、重试与采集数量。按 job、slot 查询 ingest_download 可核对状态和预期数量。collected 只是内存校验通过数，发布应核对 jkc_publish.rounds。未进入 claim 的日历、权限、名单错误须查调用方退出码。没有自动告警。
- 老系统 job_log 若由 01 另有只读授权，可独立执行以下汇总，不能在新库创建旧表或导入原始日志。只报保留跨度与状态，不读 detail，不推断清理策略。查询失败时不放宽预算。

```sql
BEGIN READ ONLY;
SET LOCAL statement_timeout='2s';
SET LOCAL lock_timeout='500ms';
SELECT status, count(*) AS records, min(started_at) AS oldest,
       max(started_at) AS newest, max(started_at)-min(started_at) AS retained_span,
       count(*) FILTER (WHERE finished_at IS NULL) AS unfinished
FROM job_log GROUP BY status;
ROLLBACK;
```

- 获批灰度顺序为独立小名单专库、全量影子专库、读侧小流量。每阶段核验授权和供应商额度、完整率、时效、失败计数、连接占用及物化视图锁等待，禁止修改主库名单拼小批。不得让影子与原采集叠加超额。任何门槛未达到即停止调用，撤掉 HTTP 开关，检查最后一次回执，读侧切回之前核实的来源。取消时事务回滚，若提交返回不确定先查回执。已发布不自动反向写库。没有更改定时器、日志保留或回放窗口。

## 08 冻结之外的公开行情回放

### 可复验的 PG14 合成验收

在只供演练的 Linux/WSL 环境，准备 02 已核准的本机 linuxpg 压缩包（PG14，解开前有两级前缀，含 bin、lib/libpq.so.5.14）和本工作区 jkc-ingest 的 Linux release 二进制。设置 JKC_PKG、JKC_BIN 为这两个可信本地文件的绝对路径，执行 bash pg14-replay.sh。使用脚本在仓库中的 LF 版本。要求 root 具备创建挂载、网络命名空间及降权的能力，系统提供 bash、util-linux、tar、ldconfig、python3。切勿在业务主机运行演练。脚本不下载内容，不需要旧站文件或口令。

脚本在私有命名空间内挂载空 tmpfs /run，隔离网络，覆盖的测试账号文件仅在该命名空间有效。新建本地 PG14（禁止 TCP），合成专库，随后执行 04 schema、07 schema、peer.sql、replay.sql。NOLOGIN DDL 所有者与 jkc_ingest 受限身份分离。脚本检查运行角色无日历更新、回放计划插入和持仓读取权。发布走真实 Linux 二进制、单连接、固定本机 peer、刷新函数与事务，测试结束停止实例并释放命名空间。没有启动定时任务。出现预期拒绝输出时继续，只有退出码 0 和 verified cycles 4 一起出现才算通过。

### 首次准备的边界

1. 04 的 closing_bridge 独立验收见 ../market/CLOSING.md。它只构造 jkc_market_stage 中经白名单筛选的收盘副本。07 不连接该库或旧库。回放由另一个隔离 PG14 实例提供 /run/jkc-identity 的 55439 socket、专库 jkc_market_replay。显式按 peer.sql 的权限条件准备，只有该库可连，不得与在线实例共享路径、账号或运行环境。专库经 04 schema、07 schema、peer.sql、replay.sql 初始化，保持无服务流量。
2. 本次脚本仅合成收盘基线。真实衔接还需单独授权从已验收的 04 副本按相同白名单传递 fund_info、fund_category、fund_fee 和 fund_daily。只取截至回放日之前的记录，禁用当日未来状态或事后费率。由 DDL 所有者重建 fund_snapshot，按 04 的投影双向核对。没有自动跨库传输、持仓、历史估值或实时行情导入。只有收盘副本时停在此处，不能伪造盘中时刻、当日申赎状态或供应商响应。
3. 独立授权的显式 trade_calendar 应逐自然日覆盖基线到次日归档，包含休市日。按交易所核实首日、末日、缺口和开闭市。不得把周一到周五等同于开市。报价、日线需要当天开市，净值需明确日历，08:30 归档需当日有记录且前一自然日开市。缺日期停在该批次，次日即使休市也要有明确记录。示例中的日期是合成测试条件。
4. 审核过的 ETF、LOF 名单按 code 去重写入 jkc_publish.replay_roster。first_day 是本轮准许参与的首个交易日，另核上市日。退市只接受独立确认的 delisted_on 与 delisting_ref，两者同时提供。无快照时先保留分类待核，不得删除、推测退市或编造报价。04 副本本身只含交集，缺快照数量需另与获准分类清单对账。只有补充了这些分类才会体现在 replay_coverage.pending_close。停牌、暂停申购、缺净值分别计数，不用页面筛选数填 expected_count。暂停申购不等于交易暂停。零量为旧兼容判断，不能证明退市。缺席时整轮停止。
5. 由审批方事先填写 jkc_publish.replay_slots，字段为 job、slot、as_of、source_ref、expected_count。job 使用 qt、day、lsjz、daily_save。source_ref 形如 public-20260612-001，指向独立审核的公开清单记录。只接收与用途获准、字段已最小化、代码分组确定的离线输入。清单应保留供应商、原始时标、版本、批准范围及文件校验依据，禁止包含密钥或私密字段。程序核对引用和正规化后的内容摘要，不能替代源文件验签。没有获准输入就不运行。
6. 逐批为独立回放进程单独设置 JKC_INGEST_REPLAY=1，禁止同时传入三种正式运行开关、PG 环境或数据库 URL。命令为 jkc-ingest --peer-replay PLAN。示例计划如下。

    {"plan":{"enabled":true,"job":"quote","slot":"2026-06-12T10:00:00","expected_count":2099,"inbox":"/run/inbox"},"source_ref":"public-20260612-001","as_of":"2026-06-12T10:02:20","keep":false}

归档不带 inbox。计划的 job 依次可为 quote、bar、nav、archive。文件沿用 --peer-once 的 50 只分片，按代码排序，编号从 0000 开始。合成时点为 10:00 报价（10:01:20 行情、10:02 收到、10:02:20 核验）、20:30 日线、22:00 净值、次日 08:30 归档。时点均为北京时间，输入 at 带时区。盘中 observed 取输入行情时间，不能晚于接收时刻，按 as_of 检查 360 秒时效。日线和净值以计划时点去重，保留真实 received_at，净值日期取输入 FSRQ。报价、日线、净值保留 replay_ref，归档价格和净值来源标记 public_day 或 public_qt、public_nav。报告日不得用基金分类、净值日、旧映射或回放日补齐。没有切片凭据时不产生估值。

### 补跑和回退

先 keep=false 试跑，数据、物化视图和两种回执一并回滚。只有获准的隔离目标才可 keep=true 按顺序保留。不能跳过清单内更早的时点。当前时点同内容重复提交不重写，同一时点改动输入会被拒绝。以 jkc_publish.rounds、replay_receipts、ingest_point 和重建的快照交叉核验。回执中的 SHA-256 覆盖按代码排序的名单及正规化后的点，归档本身无输入点，需要关联前序报价、日线、净值回执核验。断线先核回执，再决定是否补跑未成功的时点。发现已提交来源错误时停止使用该隔离副本，在新的空白隔离实例从最后可信收盘基线重新按序回放。没有逆向改写源端或自动上线操作。

## 并发刷新与升级

所有在线写入入口在原事务内执行 REFRESH MATERIALIZED VIEW CONCURRENTLY。写入、刷新和回执一起提交或回滚。刷新期间普通 SELECT 仍可读上次已提交的快照，提交后新查询可见新数据。单次刷新仍占用写入资源，其他刷新与部分 DDL 可能等待。

升级前检查 fund_snapshot 已填充，且有覆盖全部行的有效普通列唯一索引（04 的 idx_snapshot_code）。首次空库按 04 schema.sql 初始化。如果旧视图以 WITH NO DATA 创建，需由所有者在离线维护窗口先完成首次填充。并发刷新有前置条件，失败时本轮回滚，不自动降级到阻塞式刷新。

PG14 peer 的实际刷新由数据库函数执行。已有专库需要 NOLOGIN 视图所有者在维护窗口复核并重新应用 peer.sql 的函数定义及授权，单换二进制不会更新旧函数。不要扩大运行账号权限。用隔离 pg14-replay.sh 测试真实函数持锁类型、缺唯一索引时的整批回滚及恢复后重放。脚本内删除并还原索引只针对一次性合成库。


## 受控升级与验收

1. 停止旧 worker，核对未完成回执和供应商暂停。使用表所有者对隔离库按顺序应用新版 ingest/schema.sql、ingest/peer.sql。前者会更新 ingest_download 数量约束并创建监测视图，后者增加回执名单摘要和快照读回所需列权限。旧回放库不得复用为正式库。新的 replay.sql 适用于空白回放库。
2. 使用已有 peer 模板生成计划。只读命令对接原有受限本地套接字，无需启用供应商。模板可以省略 expected_count 和 roster_sha256。保留 enabled、job、slot 及原本的 inbox 或下载包装。计划输出至标准输出，失败时不可沿用临时文件。名单按目标日已上市或上市日未知的两板非货币代码合并去重排序，摘要为 UTF-8 英文逗号连接后 SHA-256 小写十六进制。审批时按当日实际范围核对数量、摘要、日历和来源预算。任何增删或同数换码均须重新生成并审核。旧计划不得直接执行。旧版回执若缺名单摘要，不再作为同槽重跑成功的证据，请核对后从新时槽开始。隔离 replay 仍用审批名单与回放回执。

    JKC_INGEST_PEER=1 jkc-ingest --peer-plan template.json > candidate.json

3. 8192 是防止异常扩张的硬上界，不代表在既有网络时限内能完成 8192 只。报价按 50 一组，净值与日线逐只请求。超过时间预算保留完整旧版，禁止用缩小名单的方式通过验收。下载领取用事务级锁，事务结束即释放。ingest_download_stalled 显示供应商暂停及超出时槽的 running。报价、日线、净值分别在时槽后 5、86、56 分钟到期。后一槽领取时仅过期 running 可转 timeout，旧进程无法再提交正常回执。blocked 必须人工核对，不能自动重试。
4. 常驻模式将每个 scope 首次启用时点写入 ingest_archive_start。当日 08:30 后每五分钟检查昨日的到期日存，原始时槽回执存在即跳过。启用之前及跨日漏跑不自动改写，查询 ingest_archive_gaps 查看近 31 天及当日未完成、缺日历时槽，较早区间按交易日核对 ingest_task、ingest_failure、ingest_watch 后使用审核过的历史批次处理。peer 是单次命令，调度与补发计划由外部控制。
5. 无来源的成交额留空。零成交保留 0，不自动推断停牌。正式发布检查逐码收盘点、正值净值及净值日、溢价和刷新后快照。冲突稀疏值不能认证原有不同收盘。迟到净值沿用到后续日时不得回退已确认的更新净值日期。检查 ingest_alert_snapshot 可对照新鲜正价、实际成交和净值，盘中点满 360 秒退出。
