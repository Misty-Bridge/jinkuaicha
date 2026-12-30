# 指数受控增量与周度汇率

本目录提供一次性 C++20 命令。时点由现有服务管理器给定，程序不注册常驻服务、定时器或新端口。指数只从受信上游接收事件，无交易、基金和个人账户接口。汇率是单独的公开周报阅读器，默认不进入实盘估值。

## 构建与复核

从本目录配置，使用与主体相同的 C++20 工具链、后端行情解析库、libcurl、OpenSSL、nlohmann/json 和 同仓 backend/calendar/calendar_reader.hpp。CMake 接受外部绝对路径参数，程序运行时不依赖构建目录。缺少同版年历头文件时只构建周度参考模块，指名构建 index-daily 会失败。授权层须固定可执行文件摘要及上游年历版本。

```sh
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DML04_CALENDAR_DIR="$CALENDAR_INCLUDE"
cmake --build "$BUILD" --parallel 2
ctest --test-dir "$BUILD" --output-on-failure
"$BUILD/index-calendar-check" "$CALENDAR_PREVIEW" 2026 "$ACCEPTED_VERSION_2026"
"$BUILD/index-calendar-check" "$CALENDAR_PREVIEW" 2027 "$ACCEPTED_VERSION_2027"
python3 -B ../reproduction/checks/verify_cli.py "$BUILD" "$CALENDAR_PREVIEW"
```

前 3 个构建与 CTest 命令离线运行。要执行后续真实年历和 CLI 接口验证，需先按[复核约定](../reproduction/REPLAY.md)指定已审资料。verify_cli.py 是只限验收的集成测试，使用 2026 和 2027 两个已核预览与临时合成数据，要求实际日期不早于北京时间 2026-12-30。它验证故意缺少 2025 的训练请求不能成功，也不会在缺少当日点位时产生估值输入。若使用隔离目标加载器，将加载器和库搜索参数追加到命令尾。正式命令没有模拟日期选项。生产安装仅按需选择 worker、approved_origin、fx_reference 组件，不安装测试程序。

## 工作目录与信任分层

ROOT 是私有工作根。授权与日历由受信审批角色按版本发布，事件由合规来源程序生成。运行角色只需受限的文件访问权限。三个角色的写权限按下面的文件划分。程序校验字段、绑定摘要并防止意外重放，不能从一个自填的 JSON 证明数据使用权、历史真实发布时间或外部授权。正式使用仍要求服务外层核验审批文件摘要和 ACL。授权记录、原文和文件内容都不放在公开网站上。

| 相对路径 | 写入者 | 约定 |
| --- | --- | --- |
| `selection/identity.json` | 选择服务 | scope=forward、系列摘要 series、按模型排序的 ids |
| `calendar/approved.json` | 审批角色 | schema=cn.exchange.approval.v1，versions 是年份字符串到已批准版本的映射。外层审批文件固定该文件原始 SHA256，包括换行 |
| `calendar/YYYY.json` | 日历发布者 | 04 的 cn.exchange.calendar.v1 年度双源资料，覆盖全部自然日，verified_ms 与 usable_from_ms 不能晚于读取 |
| `indices/authorization.json` | 审批角色 | schema=ml10.grant.v1、scope、source、series、ids、approved_ms、expires_ms、policy_sha256、allow_internal、allow_derived_display |
| `indices/inbox/N.json` 及 `head.json` | 受控来源 | 单调批号与原始字节。head 指向一个完整批次，包含 sequence 和 sha256 |
| `indices/private/` | 指数消费者 | journal/N.json 是不可覆盖回执。state.json 是可重建的最新引用和哈希链尾 |
| `indices/out/` | 指数消费者 | HHMM.json 或 history.json。使用者只接受本次命令成功且与标准输出完全相同的结果 |
| `indices/fx/` | 周度参考阅读器 | raw、journal 和 head.json 单独保管，不是指数投递箱 |

受控出口须预先创建工作根与 inbox 并按操作系统权限限制访问。文件原子替换依赖同卷 POSIX 持久化、硬链接和目录 fsync。文件按私有权限写入，不为其他账号自动扩权。授权主体、代码序或 grant 原文变化会使原账本失配，需走经批准的新根迁移并按原来源证据重新接受，不能直接把旧数值标成新系列。年度新增审批时可以在原批准清单增加年份，旧回执绑定的年份若换版则阻断复用。

## 事件与命令

```sh
"$APPROVED_EXPORTER" | "$BUILD/index-deliver" "$ROOT"
"$BUILD/index-daily" sync "$ROOT"
"$BUILD/index-daily" prepare "$ROOT" 1030
"$BUILD/index-daily" history "$ROOT" "$END_DAY"
```

- 第一条只用于有批准文档的同源程序。APPROVED_EXPORTER 由接入方提供。授权未核或时钟不全时不合成正式事件。也可由同源 C++ 出口直接按协议原子投递。投递接口一次读取一批标准输入，不能交互填写。出口只发布批次完整性，消费者另核业务语义。
- 批次只含 schema=ml10.level.v1、source、series、sequence 和 items。批号从 1 连续，最大 10 亿，每批 1 至 128 项，原始字节上限 192 KiB。同批号重送必须字节相同。新批可以重投旧事件，但传输收到或验毕时刻的改变不能刷新原解锁时刻。
- 每项必须有 id、day、basis、currency=CNY、unit=index_points、level、evidence、source_ms、first_visible_ms、received_ms、validated_ms、expires_ms、version、raw_sha256。可给 previous_close、supersedes、withdrawn，拒绝未知字段。day 为北京时间 YYYYMMDD，价格和前收是正十进制字符串，摘要为 64 位非全零小写 SHA256。
- 时间用 UTC 毫秒，满足经济时点 ≤ 有证首次可见 ≤ 上游收到 ≤ 上游验毕 ≤ 本地收到 ≤ 本地验毕。未核首发不能用爬取时间替代。official_final 的 source_ms 为经济日 15:00，实际公开较晚时 first_visible_ms 必须据实较晚。盘中 intraday 的源时点限 09:30 至 11:30 或 13:00 至 15:00 前。收盘窗口报价不能自行转成官方终值。
- 交易日与身份校验通过后按日、按代码记账。盘中新时点替代旧时点。相同经济时点订正须提供新原文摘要、新版本、精确 supersedes 及更晚的首次可见。撤回须 withdrawn=true 并省略价格和前收。缺前件、旧时间或同版本内容变化都会拦截。若错误输入已在不可变来源中提交，应保留原证据并由审批方审核重建来源，禁止跳过批次。
- sync 单次最多推进 512 个连续批次。catch_up 或 busy 时由既有调度在预算内重试，超时按无输入处理。每批先写不可覆盖 journal，最后提交 state。若中间中断，只允许重新验证同一批原文和审批，沿用原本地收到及验毕时刻。热引用按 620 个自然日保留，完整日志由外层按保存规则归档。
- prepare 参数限定 1030、1130、1430、1505。盘中源龄不超过 120 秒，当前点位相互不超过 60 秒且同半日。15:05 仅接受当日有证终值。生成、复核和实际调用者取得输入均须不晚于目标秒起点。调用者应在目标前完成，不重用其他时段结果。
- history 截至指定的已收市交易日，回溯最近 252 个交易日，至少 126 行全列可用。时钟、权限、来源或日历异常会中断。缺点位、撤回、过期、前收不符逐日记录于 omitted，不以更早交易日替补。每行 visible_ms 为所需回执最大验毕毫秒，visible 为北京时间向上取整到秒。输入按请求时已经核实的版本生成，仅能用于其后签收的周模型，不能还原过去某日所见的旧版本。

## 收益、日历与服务验收

按输入顺序，8 个价格指数为 sh000300、sh000016、sh000905、sh000852、sz399006、sh000928、sh000932、sh000933。对应全收益为 csiH00300、csiH00016、csiH00905、csiH00852、cni399606、csiH00928、csiH00932、csiH00933。债券为 sh000012、sh000013、sh000022、sh000061。basis 分别为 price、total、bond，不给全收益或债券额外加息。生产模型使用经批准的有序子集。

原始点位一律使用物理代码。模型债券后缀 `:lag1` 表示 t 日收益取 t−1 终值除 t−2 终值再减一，训练和推理同步。其余列取当前点位除上一交易日终值再减一。前收若有必须严格一致。绝对收益达到 50% 时与服务共同拒绝。两天回看都先核交易日历，即使是纯价格池。2024 至 2027 年内若旧冻结年历有记录，还会逐日比对。未来年份只有 04 新年度文件和受信批准版本均具备时可加载。整个系统另受下游支持年份限制。

退出码 0 和 ready 同时成立才能消费指数向量。3 表示当前无可用输入或未追平，2 表示调用或存储失败。prepare 与 history 顶层含 schema=ml10.c5.v1、scope=forward、series、source、ids、day、generated_ms、sequence、head_sha256、grant_sha256、identity_sha256、calendar_versions、calendar_approval_sha256、authorized 和 allow_derived_display。调用者在签收和使用前复核来源指针、策略和日历摘要。indices.version 是去掉 version 后的 indices 对象按 nlohmann 默认有序 dump 的 SHA256，history.version 是 rows 数组按相同方法计算的摘要。指数列 available_ms 取两个来源首次可见时刻的较晚者，received_ms 和 validated_ms 分别取两个本地收到及验毕时刻的较晚者，expires_ms 不超过两端及许可的最早到期。信息不足与选择性模型主动拒答分开统计。

## 周度外汇参考

```sh
"$BUILD/index-h10" update "$REFERENCE_ROOT"
"$BUILD/index-h10" read "$REFERENCE_ROOT"
"$BUILD/index-h10-case"
python3 -B ../reproduction/checks/verify_h10.py "$DATA"
```

上述四个命令中，index-h10-case 只使用临时合成数据。verify_h10.py 要求原版本地研究资料。仅 update 有网络能力，固定 [Federal Reserve H.10 Weekly](https://www.federalreserve.gov/releases/h10/current/)，不跟随重定向，校验 TLS，保留原始字节、原文摘要、实际收到和验毕时刻。read 仅读本地并复核原文。相同数值版本不刷新首次收到。成功间隔至少 24 小时。传输失败按 15 分钟、1 小时、6 小时退避，重定向或客户端错误至少 24 小时暂停，遵守更长的 Retry-After。最新尝试失败、内容无法复核或距发布日纽约午夜已满 14 天时不返回旧值。

[美联储发布安排](https://www.federalreserve.gov/releases/H10/) 通常为下周一美东 16:15，联邦假日顺延。页面实际只取发布日期，release_day_ms 是纽约当地午夜，不能用作首次发布时间。保持 first_visible_ms=null、formal_eligible=false、intraday=false。两腿须对应同一日，以一美元兑换的人民币数除以一美元兑换的港币数得到每港币的人民币数。两腿均 ND 则缺失，只有一腿可用或日期错配则拒绝整周。变化率使用表内最后两个有效日并显示起止日期，不能冒充实时或前一自然日涨跌。当前纽约时区核验范围至 2027 年，超界关闭。

来源边界见 [用权说明](../RIGHTS.md)。

## 使用时限与两端互认

重复投递只能复用同一原始序列的相同字节。追平过程中 catch_up 的 authorized 与 allow_derived_display 同为 false。前收在校验有效十进制量纲后，去除无关的整数前导零与小数末尾零，再比较原串，避免高精度来源在浮点舍入后错误相等。

history 可用包的 expires_ms 是权限与所有实际入选行必要输入的最早到期毫秒。生产者在生成前和写后核对，选择服务还应在使用及最终签收前复查，实际时刻必须严格早于 expires_ms。已被 omitted 排除的行不缩短剩余历史的有效期。过期或时钟倒退时不返回旧矩阵。

## 非交易日披露

[区间与时钟](OFF_SESSION.md) 说明周末披露与跨年复市的价格、债券基期和受限恢复条件。休市日及未知年度的指数事件整批拒绝。禁止填零、借用前一交易日收益、把披露日当作新的交易日。示例测试的合成授权、虚构时点和固定序号仅在临时目录使用。
