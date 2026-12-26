# 独立合成行情单元

仅适用于隔离验收集群。该单元与受限行情使用不同目录、系统用户、只读角色、数据库及端口。不要在已有业务库运行 schema.sql，不要在共享角色上变更权限。

## 准备

1. 先核对受信发布清单、Linux 架构、可执行文件与同版 crates/market/schema.sql 摘要，复核建表脚本中的估值视图及依赖。检查内存、连接配额、端口与命名冲突。专用进程账号 jkc_rc7m 使用无登录 shell、锁定密码，程序 /opt/jkc-rc7/market/jkc-server 由管理员持有，只读可执行。单元内的附加组用于 Unix socket，数据库数据目录应保持仅属主可访问。
2. 仅在合成 PG14 内以维护身份建空库 jkc_rc7market 及同名 LOGIN NOINHERIT 角色，无密码、无特权、无角色成员，连接上限 2，默认事务只读。撤销新库和 public schema 对 PUBLIC 的默认授权，仅授予运行角色 CONNECT、USAGE。管理员在新库单事务加载同版 schema.sql。运行角色不得拥有表、视图或 schema。
3. 基础 SELECT 只授予 fund_snapshot、fund_info、fund_daily、fund_fee、fund_holdings、fund_category、asset_master、asset_daily、fund_asset_map、trade_calendar。确认视图定义后才额外授予 fund_est_verified 的 SELECT。不授予 fund_est_nav、fund_est_evidence、采集表、身份表或任何写权限。检查有效列权限与角色继承。
4. 在合成集群 peer 映射中单独追加以下映射与准入规则，后者放在最终拒绝规则之前。保留原规则，校验解析无误后只通知该合成集群重读。不得变更其他集群。

~~~text
# pg_ident.conf
rc7_market jkc_rc7m jkc_rc7market
# pg_hba.conf
local jkc_rc7market jkc_rc7market peer map=rc7_market
~~~

## 启停与验收

预先核对单元内容、私有挂载、显式 market 模式、回环绑定和资源上限。只安装已核验的静态单元，禁止 enable。以下操作仅在隔离验收机执行。

~~~sh
systemd-analyze verify ./jkc-rc7-market.service
systemctl daemon-reload
systemctl start jkc-rc7-market.service
systemctl show jkc-rc7-market.service -p UnitFileState -p MemoryCurrent -p NRestarts
curl --noproxy '*' -sS http://127.0.0.1:18088/healthz
curl --noproxy '*' -sS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:18088/readyz
~~~

空快照就绪应为 503。由维护身份仅写新库合成样本并刷新 fund_snapshot。核对就绪 200、健康服务名、默认过滤、跨页、子集查询、四位收益与零值。检查图表只呈现已验证估值，撤销对应合成证据后估值为空。身份、自选、管理与模块路径应为 404。串行停启后复验，清空本次样本并刷新快照，核对各表与快照均空且就绪恢复 503。

## 回退

~~~sh
systemctl stop jkc-rc7-market.service
ss -lntH 'sport = :18088'
~~~

确认无监听及残留连接。保留静态单元与空库可按需再启动。若另行批准彻底撤除，先核对无其他使用者，再只撤本节新增的两条 peer 规则，重读合成集群，按安装记录移除专用空库、角色、服务文件、程序和系统账号。不要覆盖并行更新的配置或停止共享数据库。
