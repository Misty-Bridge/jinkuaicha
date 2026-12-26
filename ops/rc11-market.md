# 隔离行情价格验收与撤回

仅用于已按 [rc7 验收指南](rc7-market.md) 建好的空白合成库。两版共用回环端口、运行身份和只读库，不能同时运行。保留旧版目录和单元。新版只按需启动，验后停止。

## 启动条件

1. 先核对批准的独立 Linux 行情包、冻结源、目标架构与校验清单。管理员将核验通过的可执行文件放入独立目录 /opt/jkc-rc11/market/jkc-server，运行身份只读。不要替换旧文件或链接。
2. 确认合成集群已运行，旧版 inactive，18088 无监听，新单元没有其他来源或覆盖配置。核查内存和连接余量，给该实例预留两条普通连接，另留至少一条维护连接。资源不足则退出。
3. 比对同版 schema 与就绪 SQL。仅允许原 jkc_rc7m 经 peer 访问 jkc_rc7market 同名库和角色，保持默认事务只读，限十个基础关系和 fund_est_verified 视图 SELECT。拒绝估值原表、证据、采集表、身份库和全部写权限。若依赖不符立即停止，不能扩大权限或修改共享配置。
4. 检查目标合成库所有夹具涉及的表和物化快照为空。安装前在模板目录检查单元。安装后仅手动启动，不启用自启。

~~~sh
systemctl is-active jkc-rc4-db.service
systemctl show jkc-rc7-market.service -p ActiveState
ss -lntH 'sport = :18088'
systemd-analyze verify ./jkc-rc11-market.service
# 确认以上结果及单元安装无误，再继续
systemctl daemon-reload
systemctl start jkc-rc11-market.service
systemctl show jkc-rc11-market.service -p UnitFileState -p MemoryCurrent -p NRestarts
ss -lntH 'sport = :18088'
curl --noproxy '*' -sS http://127.0.0.1:18088/healthz
curl --noproxy '*' -sS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:18088/readyz
~~~

要求仅绑定 127.0.0.1，进程私有挂载中合成 socket 与指定集群 inode 相同。空库存活 200、就绪 503。加载样本后就绪 200，/api/v1/health 的服务名为 market。身份、管理、自选和模块路由均 404。所有请求串行，仅回环，不注入供应商或实时行情。

## 合成样本与断言

以下代码、日期和数值均为合成样例。由独立维护身份在已核验的专库单事务建样本。以合成交易日 D 为最新日，全部加入 LOF，申购与赎回开放、两项费率为零，除表内标注外均不停牌。用唯一测试名称并记录本次代码集合。写入 fund_info、fund_category、fund_fee 和 fund_daily 后刷新 fund_snapshot。不要修改原始值来适配断言。

| 合成代码 | D 收盘 | 净值 | 存储溢价百分数 | 目的 |
| --- | ---: | ---: | ---: | --- |
| 000001 | NULL | NULL | NULL | 缺价格 |
| 000002 | 0 | 1 | NULL | 暂停申购，检验先排序后回算 |
| 000003 | -1 | 1 | -200 | 另加 D 前一日收盘 1.5、净值 1、溢价 50 |
| 000004 | 0 | 1 | -100 | 可申购，防止旧溢价污染结果 |
| 000005 | 1 | 1 | 0 | 真实平价 |
| 000006 | 0.9 | 1 | -10 | 正价折价 |
| 000007 | 1.1 | 1 | 10 | 正价溢价 |
| 000008 | 1.1 | 1 | 10 | 并列排序 |

在 /api/v1/funds 下核验以下请求。比较原始 JSON 的 null 与数值，不能将缺键、字符串或占位零视为同一结果。

- GET ?filter_mode=lof&sort=premium_rate&order=desc&size=2 分两页，六位代码尾号依次 7、8 和 5、6。升序为 6、5、7、8。默认总数 4，valid_count 为 4，flat_count 为 1，discount_count 为 1，premium_count 为 2。再 POST /query，JSON 中用相同排序和全部样本代码，核对分页与次序。
- 加 show_missing_premium=true 和 show_unpurchasable=true 后共 8 条，降序末尾固定为 1、2、3、4，前四项不变。无效值不得参与统计或落在有效值之间。再加 premium_max=-50 应返回 0 条。原始快照按 premium_rate DESC NULLS LAST, code ASC 排序时，1 和 2 均位于空值尾部；不得把 2 的空值在排序后补算为负百分之百。
- 对 1 至 4 逐一 GET /{code}。close、price、premium_rate、profit_premium_rate、est_premium_rate、premium_status 必须为 null，price_source 为 missing。GET /{code}/profit 必须 available=false，金额占位不得视作收益。3 的最新日不能用前一日正价替换，图表 D 当天价格与溢价均为空。另核对 /api/v1/data/fund/{code} 的当日 close、premium_rate 同为空。
- 5 的价格为 1，溢价与四位收益输入均为数值 0，收益不可用的原因是无折溢价。6、7 的四位收益输入分别为 -10、10，传 commission_rate=0&commission_min=0&max_capital=1000 后两者均可测算，方向相反、收益金额均为 100。另将 8 当日收盘改为 1.0012、存储溢价改为 0.1234，刷新后详情 profit_premium_rate 应为 0.1234。恢复 8 原样并刷新，再检查并列顺序。

## 估值来源与清理

按冻结版 crates/market/tests/api.rs 的 fund_est_evidence 构造方式，为 7 补一条 D 前一日有效日线和相应的合成季度持仓。使用符合约束的合成报告期、同日净值 1 及收盘前的估值切片 1.02，记录切片主键。只在维护侧写入，应用始终只读。每次更改日线后刷新合成快照。

1. 仅有原始估值时，验证视图对该主键返回 0 行，GET /000007/chart?days=2 对应日 est_nav 为 null。
2. 补入与原切片完全匹配的合成证据，验证视图返回 1 行，历史图表对应日返回 1.02。不能用历史切片断言盘中实时估值。
3. 仅删除该主键的合成证据，保留原始切片，确认视图恢复 0 行且图表为空。复测列表次序。单独停启新版后再查一次，确保无缓存旧值。
4. 验收成功或失败都要核对夹具归属。仅清理本轮合成证据、估值、持仓、日线、分类、费率和基金信息，刷新快照并逐表验空。检查就绪恢复 503、异常重启和内存事件无增量。若夹具归属不明，停止新单元并保留现场，禁止整库清理。

## 回退

~~~sh
systemctl stop jkc-rc11-market.service
systemctl show jkc-rc11-market.service jkc-rc7-market.service -p ActiveState
ss -lntH 'sport = :18088'
~~~

默认回到两版均已停止、端口释放、旧文件保留的状态。若需单独复现旧版，在确认无监听、库为空且兼容后另行手动启动 jkc-rc7-market.service。不要将未通过非正价格检查的版本接入外部流量。不要停止合成数据库或账号服务。
