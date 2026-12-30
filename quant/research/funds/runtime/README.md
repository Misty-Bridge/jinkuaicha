# 名单检查与基金数据签收

这里的 C++20 程序只接收已在本地提供的 JSON 及核验材料。它们不会连接行情服务、生成审批、启动常驻进程或替换在用名单。使用具备文件锁和原子重命名的本地文件系统。每个根目录指定一个写入者，且只允许受信供数进程写入。

## 复验与安装

从本目录执行以下命令即可使用严格限定日期的合成日历。试验版本允许固定时钟，不可安装作实际签收。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

实际构建必须提供两份经过审核的外部头文件。目录 INDEX_HEADERS 含 cn_calendar.hpp，目录 CALENDAR_HEADERS 含 calendar_reader.hpp。请把路径指向已独立验收的版本，单独使用新的构建目录。

```sh
cmake -S . -B build-runtime -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DML07_INDEX_DIR="$INDEX_HEADERS" -DML04_CALENDAR_DIR="$CALENDAR_HEADERS"
cmake --build build-runtime -j2
cmake --install build-runtime --component receipts --prefix "$INSTALL_ROOT"
```

正式目标不读合成时钟，不允许使用 fixtures 下的日历。用隔离年历试验回放时保留 BUILD_TESTING，另传 -DML07_CALENDAR_TEST_ROOT，指向含 calendar/pins.json 和对应年度核验材料的隔离根。正式年度审批、签收策略、名单和基线均需另行提供。

## 签收接口

下表中 ROOT 表示单个基金状态目录，日期参数为北京时间 YYYYMMDD。合成契约示例见 [test_receipts.py](test_receipts.py) 和 [test_weekend.py](test_weekend.py)。其模拟授权和固定时间只用于测试。

| 调用 | 行为 |
| --- | --- |
| fund-receipts init ROOT ROSTER BASELINE | 校验 200 个不同的六位代码，锁定名单与净值基线文件的原始字节摘要。内容相同可重放。 |
| fund-receipts ingest ROOT | 从标准输入读一批 JSON，成功时输出本地序号和版本摘要。 |
| fund-receipts sync ROOT INBOX | 单来源、单范围，文件以 12 位来源序号和 .json 后缀命名，.partial 跳过。一次最多提交 32 个新批次。 |
| fund-receipts replay ROOT | 校验版本和前序链后，以 JSON Lines 输出已签收的回执。 |
| fund-receipts export ROOT YYYYMMDD | 在当日、策略和日历仍有效时生成当前可用的净值、上一交易日锚点、动作和阻断原因。 |
| fund-receipts first ROOT YYYYMMDD | 仅输出具备独立首发证据的交易日净值批次。 |

每批包含 scope、source、source_sequence、roster_hash、rows。每批 1 至 500 行，同一代码、估值日、类型不许重复。单批验证完成后才提交。多文件同步中途失败时，此前成功的批次继续有效。按原始序号和内容重放即可，不能拿新数据覆盖已签序号。上游对同一日的更正需附上一个来源版本，以新序号追加。收到、验毕、有效、首次可见是不同的时刻，历史观察不能补签成首发。

research 范围不进入正式导出。forward 必须具备 ROOT/policy.json、同级 selection/identity.json、calendar/approved.json 和可核年度版本，名单、系列、授权依据及基线需与当前状态一致。真实供数需在上游验证证明材料，不能仅靠布尔字段宣称获授权。生效期间、时钟、序号、许可或摘要异常会中止本批。调用者只可使用退出码为零的完整结果，缺项须明确降级。

周末或年中、年末非交易日的已确认净值保留真实日期进入 latest_nav。若它晚于既有锚点，将阻断相关估计，不能挪到交易日计算收益。缺动作与已核无动作分开。动作须同份额、完整且仍在有效期内。下游必须再检查动作、指数和市场数据是否各自具备资格。

## 场内规模

fund-census SNAPSHOT SHA256 从原始文件字节核对摘要，按 ETF 和 LOF 各板单独检查。输入契约为 fund.census.v1，见 [合成样例](roster/test_census.py)。分别核基准日及当前日沪深两板四张完整表，以场内份额乘同份额单位净值，按十进制整数交叉校验边界和相邻五名。日期、名单及证据有冲突时退出 2。若前一百名与其余对象的规模范围重叠、存在未决缺项或缺少独立核查，输出审计结果并退出 3。退出 0 也只表示候选通过规模复核，仍需单独的业务与来源授权。
