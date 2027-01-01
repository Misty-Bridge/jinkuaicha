# C++20 跨日成交额补证 v1

源文件只含通用逻辑和合成夹具。仅供受信采集端使用，无 HTTP 接口、外发、调度器或在线授权。兼容含 jkc_core、archive_daily、jkc_archive_revision 的 PG14 旧行情库。首次范围限深市 ETF 的正量实价、已确认净值且成交额 NULL 的人工终态缺码。不会写入日线、交易日历、旧任务或正式修订表。历史缺行、零值、停牌、复权线、跨代码、原始价格不符、已有正式修订一律不采用。既有 observation 要求采集日同交易日，不应放开该限制。

## 接入

在后端构建时显式开启 JKC_LATE_AMOUNT，受信消费端链接 jkc_late_amount 并包含 late.hpp。模块本身不联网。调用方负责证据签收、可信来源许可、原文保留、身份检查、队列和任务授权。schema.sql 由独立 DDL 角色仅在空的目标表名下执行一次。未登记前不调用本库。旧端保持原行为。停用时停止新入口，撤去专用授权，保留两表与原件以备审计，不回删旧证。

- 受信采集进程按 day/code 分组。来源限定交易所目标、同日正成交对照、东财同批目标与对照、腾讯不复权日线，顺序固定。day 是沪深交易日。控制码由采集器预先指定，与目标不同。四件均须真实取得于该日之后，批次接收跨度最多 15 分钟。Body.raw 为原始字节，received_ms 为完整接收 epoch 毫秒，collector_sha 为对应获批采集器版本。接收时间来自受信端，禁止从客户端、旧源报价时间或文件修改时间推断。先经原有发布校验和证据登记，再导入。原文留在既有证据库，补证表仅存摘要、来源、时间、版本和数值。
- inspect 取得当前旧账和日线摘要，或 null。合并四件生成 Bundle，由受信签收进程用 fingerprint 固定清单并单独存入持久队列。消费端只按已登记的摘要调用 ingest，不能拿未核包现场重新算期望摘要自证。重复包只保存一次；遇序列化冲突整笔重试一次，其余故障向上抛出，不通知成功。提交后回执丢失可重领同包。收到独立的矛盾金额会保留证据且 current 返回 conflict 和空金额，不选最新覆盖。两种情况都不得记作原归档成功。
- current 每次检查当期前像，报告 supplemental、missing、ineligible 或 conflict。仅返回增补字段，金额为十进制字符串。原始元额最多六位小数，rounded 是 PG numeric(16,2) 建议值。东财价格千分之一元，量按手，与深交所和腾讯原始日线核对。只要原行变动或已正式修订，旧补证对当前读取失效。写入和读取均按事务快照判定，后续正式操作必须另行在本身事务中复核。冲突解除需单独审核，v1 不提供强制覆盖入口。
- 实时决策只能调用 freeze 和 replay，禁止把 current、报价时间或 recorded 当成历史可见时间。freeze 使用新的可重复读事务，仅能冻结当时已提交且通过核对的记录。锁定时刻取数据库实际时钟，deadline_ms 由受信策略提供，必须在未来五分钟内。首次锁定超时拒绝，缺失也写一条；相同 run_key、日期、代码重复调用读回相同结果，截止时间不一致拒绝。并发冲突仅再试一次。replay 不存在即失败，后来的补证不可倒灌。locked 是读取锁定时刻，不是发送时间。每只代码独立，不能替代全名册原子封存。策略仅可使用成功回执，锁后另有迟到、可用性和名单检查的继续执行。


## 三个独立身份

使用三个非属主 LOGIN 和三个独立的 Unix socket 连接池。分别绑定不同的本机服务用户，由 PostgreSQL peer 映射。禁止 SET ROLE、角色成员关系、超级用户、BYPASSRLS、复制、建库、建角色、数据库或 public 模式 CREATE、授权转授、业务表写权限及两种写权限共用。检查 PUBLIC 权限，尤其 PG14 默认 public 模式的 CREATE。先在隔离库评估，不能在共享库直接撤销其他服务依赖的权限。

每个身份仅需要目标库 CONNECT、public 模式 USAGE，以及 trade_calendar、fund_info、fund_category、archive_daily、fund_daily、jkc_archive_revision 和 jkc_late_amount 的 SELECT。其余权限如下。合成测试的完整授权示例见 test_roles.py。

| 进程 | 额外读取 | 允许的 INSERT 列 | 启动后调用 |
|---|---|---|---|
| 只读检查 | jkc_late_freeze | 无 | inspect、current、replay |
| 受信采集 | 无 | jkc_late_amount 的 fingerprint, day, code, legacy_sha, daily_sha, raw_cny, first_received, proof | 核实独立清单后调用 ingest |
| 逐码锁定 | jkc_late_freeze | jkc_late_freeze 的 run_key, day, code, deadline_ms, result | 按策略批准的键和截止调用 freeze |

写者可按所授 SELECT 回读。未授予采集角色锁表读取权时不能 replay。两个时间列 recorded、locked 由数据库填充。直接授权、继承、PUBLIC 或表级 INSERT 都不可放开这两列。写入事务开始和实际写入后复核权限。部署方仍须隔离权限变更与写入窗口，独立检查其他表、函数和数据库权限。库不能约束绕开它的直连 SQL。

## 从仓库根目录构建和调用

需要 Linux、CMake 3.22+、C++20、OpenSSL、libpq、nlohmann_json 3.10+。默认后端不开启此模块。以下只构建库和本地只读命令，不建表、不安装服务、不启动任务。也可单独用 cmake -S backend/late_amount -B out/late -DJKC_BACKEND="$PWD/backend" 配置。

    cmake -S backend -B out/late -DJKC_ARCHIVE_ONLY=ON -DJKC_LATE_AMOUNT=ON -DCMAKE_BUILD_TYPE=Release
    cmake --build out/late --target jkc_late_read --parallel 2

仅在已独立完成建表和授权的隔离库上，以非 root 只读身份运行。PGHOST 是本机 socket 绝对目录，PGPORT 是端口号，PGDATABASE 和 PGUSER 是数据库名与只读登录名。以下变量由宿主设置。示例只展示调用形式，运行前需提供合成日期、代码及已存在锁的键和截止毫秒。返回 JSON，不输出原件。非零退出代表不可用，不能降级为业务成功。

    read_late() {
      env -i PGHOST="$PGHOST" PGPORT="$PGPORT" PGDATABASE="$PGDATABASE" PGUSER="$PGUSER" \
        "$PWD/out/late/late_amount/jkc_late_read" "$@"
    }
    read_late inspect "$day" "$code"
    read_late current "$day" "$code"
    read_late replay "$day" "$code" "$run_key" "$deadline_ms"

独立构建时命令位于 out/late/jkc_late_read。写侧仅提供 C++ 调用接口，宿主链接 jkc_late_amount，包含 late.hpp。两个进程分别使用自己的连接池，不要复用 HTTP 身份。以下分别为各自处理函数中的调用。

    auto receipt = jkc::late::ingest(collector_pool, bundle, registered_digest);
    auto snapshot = jkc::late::freeze(lock_pool, day, code, run_key, deadline_ms);

此目录不包含生产原件、签收服务、全名册封存或采集调度。缺少这些条件时保持停用，不得用测试适配器代替。停用只需停止消费并撤回专用授权，保留既有数据和审计记录。

## 断网回归

另需 Python 3.10+、PG14 工具、可创建网络命名空间的 Linux 隔离环境。将 JKC_PG14 设为 PG14 的 bin 绝对目录，构建路径需允许降权后的测试进程访问。测试只启动临时 Unix socket 实例，自建合成数据。测试适配器不安装，不能用于服务。

    cmake -S backend -B out/late-qa -DJKC_ARCHIVE_ONLY=ON -DJKC_LATE_AMOUNT=ON -DJKC_LATE_AMOUNT_QA=ON -DBUILD_TESTING=ON
    cmake --build out/late-qa --target jkc_late_read late_amount_test_adapter --parallel 2
    unshare --net ctest --test-dir out/late-qa --output-on-failure --no-tests=error
