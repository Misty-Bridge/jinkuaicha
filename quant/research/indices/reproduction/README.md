# LOF 与 ETF 风格反演的指数输入

本模块只处理公开指数、汇率和时钟。它不读取基金的成交价、持仓、净值标签、账户资料或生产数据库。公共行情仅作本地研究，所有真实原文、回执、矩阵和清单保留在仓库外。同仓库公开行情解析器用于研究读数。生产程序位于上级目录的 daily。

[研究方法与证据](METHODS.md) 说明六类序列、时区、可用性、训练窗筛选和文献来源。下文中的 `DATA`、`BUILD`、`CHECK`、`NEW` 均由调用方指定为绝对路径。每次重建都使用空目录，保留原有冻结件。

## 构建与离线验证

需要 CMake 3.22、C++20、nlohmann/json 3.10 以上、libcurl、OpenSSL 和 PostgreSQL 开发头文件。Linux 环境需可用的 UTF-8 和 GB18030 转码模块。行情库只链接公共解析与传输所需函数，工具无数据库连接、监听器或自行触发的任务。若只需历史日线和筛选，主项目可加 `-DINDEX_TICKS=OFF`。

从本目录运行。默认 CTest 仅使用合成输入，无需行情。下列涉及 DATA 和 NEW 的历史命令另需独立批准的研究资料、校验记录和空输出目录，按[复验约定](REPLAY.md)设置。

```sh
SRC=$PWD
cmake -S "$SRC" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD" -j2
ctest --test-dir "$BUILD" --output-on-failure
cmake -S "$SRC/availability" -B "$CHECK" -DCMAKE_BUILD_TYPE=Release
cmake --build "$CHECK" -j2
ctest --test-dir "$CHECK" --output-on-failure
python3 "$SRC/availability/verify_lag.py" "$DATA"
python3 "$SRC/verify_alignment.py" "$DATA"
python3 "$SRC/verify_commodity.py" "$DATA/commodity"
python3 "$SRC/verify_issuer.py" "$DATA"
```

开发机与 Ubuntu 22.04 的 GCC 11.2 工具链均做过独立核验。可用 CMake 标准选项 `-DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN"` 指定部署目标。交叉运行需加载与目标 libc 匹配的 gconv，包含 GB18030。仅检测退出码 3 会漏掉中文解码失败，应同时断言 `reasons`、源时刻和可用列数。基准时区表由 [IANA](https://www.iana.org/time-zones) 2026c 派生，按 `zones.py` 的输出与 `../transitions.inc` 比较。运行时不要求 GCC 15 或 Python。日历过期时应重新核验交易所公告后换版。

## 研究目录与构建顺序

| 子目录 | 内容 | 可用性 |
| --- | --- | --- |
| full | 138 条境内指数原始候选，另有境外指数和汇率，640 个境内交易日 | 开发档，外盘禁止按同日直接合并 |
| commodity/v1 | 上期所 8 条商品指数的收盘、结算、收益与原日期记录 | 开发档，夜盘按交易日归属 |
| alignment-v1 | 149 列原始候选、外盘与币种时钟、126 日训练示例 | 仅跨市历史情景 |
| extra/v1 | 编制方 8 条价格、8 条全收益和 4 条债券的 2180 日独立档 | 与 full 并列保留 |
| early-v3 | 2018 至 2023 年 1457 日的 price12、price8、total8 和 clock | 事前锁定同日终值情景 |
| early-v3-lagBond1 | 同日 8 条价格与延后一个境内交易日的 4 条债券 | 预定时钟敏感性 |
| forward | 每次实际单批请求的原文和签收记录 | 本地影子，正式资格始终关闭 |

现有真实原文无需再次联网即可重做主要输入。在 `NEW` 下仅创建尚不存在的子目录。原始清单含签收时刻，应将原件一同存档。新归档的创建时间随实际执行更新，核对矩阵与日期表的摘要。

```sh
"$BUILD/index_issuer" assemble "$DATA/extra" "$NEW/issuer"
"$BUILD/index_shfe" assemble "$DATA/commodity" "$DATA/full/levels.csv" "$NEW/shfe"
"$BUILD/index_align" "$DATA" "$NEW/alignment"
"$CHECK/index_freeze" "$DATA/extra/v1" "$NEW/early"
"$CHECK/index_lag_bonds" "$DATA/early-v3" "$NEW/lag"
python3 "$SRC/availability/verify_lag.py" "$DATA" "$NEW/lag"
(cd "$DATA/full" && "$BUILD/window" 2026-12-25 252)
```

`index_freeze` 校验三个原始档的清单和收益摘要。`index_lag_bonds` 锁定原 early-v3 清单，故意拒绝新建时间不同的副本。四债收益的位移发生在矩阵构造阶段，后续训练和推理读取同一份文件，禁止再次位移。首日无收益，滞后版次日仍缺四债，空值不补零。`verify_lag.py` 逐列从原点位按十进制复算。`verify_alignment.py` 使用 pandas 与 SciPy，独立核对外盘日期匹配、币种换算及训练窗相关分组。

下面的 QA 命令可在 Linux 一次复建全部 33 份 CSV，按原始摘要校验，另以合成反例验证训练窗不读取未来。运行前替换两个未使用的测试目录名，输出均在 `$DATA/qa`。新入口 index_screen 限定境内 126 至 252 个连续开市日，明确排除空值和常数列，给出所有身份及剔除原因。第三个命令只读，完整输出 JSON。

```sh
python3 "$SRC/availability/rebuild.py" "$DATA" "$BUILD" "$CHECK" my-rebuild
python3 "$SRC/availability/verify_screen.py" "$DATA" "$CHECK/index_screen" my-screen
"$CHECK/index_screen" "$DATA/full" 2024-11-29 126 96
```

## 增量与实测

已授权的调用方按数据许可决定是否开启获取。离线测试不会主动访问行情服务。历史命令 `collect START END ABSOLUTE_POOL` 在当前研究目录的 raw 下新增区间，参数为 ISO 日期。每区间少于 640 个开市日，保留少量重叠供订正确认，stdout 单存采集日志。FRED 返回当前完整历史版本。保留各次原文，按新版本关联原文目录，再于独立目录执行 `matrix ABSOLUTE_POOL`。重合点位冲突会中止，拒收文件和缺列必须另审。矩阵生成仅在全新工作目录执行。verify.py 只核对原摘要。

`index_issuer fetch DIR price|total|bond` 与 `index_shfe fetch DIR` 按各自固定表获取发行方研究档，并跳过已存在的原文。发行方历史 API 的请求区间为固定实验版本。获取失败不得用其它口径的点位补齐。收盘与结算分表，商品超额收益和全收益分开。

盘中由已有调度程序单一调用，最多 48 个有序境内指数。一次调用只发一个请求，禁止与其他采集实例重复。下列命令仅展示接口。常规模式使用 capture，收盘窗口改用 capture-close。获批前不执行在线调用。

```sh
"$BUILD/index_tick" capture "$DATA/forward" "$IDS"
"$BUILD/index_tick" capture-close "$DATA/forward" "$IDS"
"$BUILD/index_tick" read "$DATA/forward" "$SEQ" "$DECISION_MS"
"$CHECK/index_gate" "$DATA/forward" "$SEQ" "$DECISION_MS" intraday "$IDS"
```

`IDS` 是带交易所前缀的逗号分隔列表，`SEQ` 是本地严格递增的序号，`DECISION_MS` 是不晚于当前时钟的 Unix 毫秒。收盘复核将最后一条的 intraday 改为 close。调用者检查退出码及完整 JSON。0 表示通过输入检查，3 表示未就绪、缺数或失效，2 表示调用失败。检查程序还会对证据缺失或不匹配返回输入不可用。read 返回当时可读的点位，gate 仅报告资格，不给出收益、估值或方向。

每批保留原文 raw.bin、acquisition.json、receipt.json 和 receipt.sha256。读回校验本批及直接前驱，复算当时时效。gate 再核对封存时已接受的逐项身份、源时间、币种、单位、点位、昨收和报价摘要。重新解码不能放宽原接收状态。文件哈希用于发现内容变化，不能单凭本地文件证明外部发布时间和授权。

盘中盘别、新鲜度、可见时刻与版本缺一不可。15:00 至 15:02 的影子报价从 15:02 起过期，不能填充 15:05 正式决策。若来源、时点或模型授权缺失，业务层应独立标出缺失原因，仅展示符合条件的已披露资料。


## 后续冻结与独立接入

[受控增量、行情证据与汇率命令](../daily/README.md) 单独构建，使用经批准的双源年度日历。历史重放保留当版固定日期和时区假设。原始价格和全收益指数分列，债券滞后一日只在标有 lag1 的系列上实施。指数外部授权与汇率周报的边界见 [来源使用说明](../RIGHTS.md)。[事后行业核验字典](industry/README.md) 仅用于约束有逐股资料的比较，不进入训练。

冻结的 2022–2024 附加输入与 2015–2020 上海样本扩展均使用历史归属日，不能当作真实当日签收。上海样本只用于异期且地域受限的敏感性分析。2017 单列，2018–2020 已在此前方案中用于预热和校准。2016 年两次全市场熔断的股票终值时点在 clock.csv 单独标记。时钟可申明的范围参见 [方法说明](METHODS.md)。

```sh
"$CHECK/index_freeze_s" "$DATA" "$NEW/holdout"
"$CHECK/index_freeze_sh" "$DATA" "$NEW/shanghai"
python3 "$SRC/availability/verify_s.py" "$DATA" "$NEW/holdout"
python3 "$SRC/availability/verify_sh.py" "$DATA" "$NEW/shanghai"
```

两套校验均从基础点位独立按精确十进制重算并比对原冻结文件 SHA256。仅输出源输入核验统计，不读取基金标签和结果分数。
