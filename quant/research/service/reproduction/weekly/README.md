# 研究周的离线核验

这里复核的是以 2027 年 1 月 4 日为首日的预定研究周。保留了固定样本范围、时间边界、数据契约和拒绝条件。目录中没有原始数据、私有摘要、模型或任何数据访问权。希望只验证程序和时序时，直接运行[合成检查](../../README.md)即可。

## 先核对归档

最稳妥的复查方式是让只读程序按原时点重算已封存的模型。它使用原有输入、真实签收时间和独立保存的两份摘要，记录这次核验的实际时间。它没有写模型、生成授权、回填日期或发布的入口。

从已审核的证据清单分别取得以下参数。不要从待验证的文件自行读取摘要来证明该文件可信。路径与时间由档案保管方提供。

| 参数 | 对应原件 |
| --- | --- |
| CAL_INCLUDE | 归档时使用的双交易所日历读头目录，内含 calendar_reader.hpp |
| ROSTER_DIGEST、META_DIGEST | 监控清单 monitor.txt 和 monitor.csv 的原始字节摘要 |
| NAV_DIGEST、COUNTS_DIGEST | live/train/nav.csv 与 live/coverage.csv 的原始字节摘要 |
| PRICE_DIGEST、BOND_DIGEST | 各自的 manifest.json 原始字节摘要，另核验所含的 returns.csv 摘要 |
| APPROVAL_DIGEST、APPROVED_MS | 审批文件 approved.json 原字节摘要与实际批准的 Unix 毫秒时间 |
| CAL25、CAL26、CAL27 | 日历审批指定的三份年度版本号，和各自文件摘要分开读取 |
| SIGNED_INPUT_DIGEST、SIGNED_SUMMARY_DIGEST | 已另行存证的 sealed.json 与 review.json 的 hash 字段。程序按去掉顶层 hash 后的规范 JSON 重算，不能使用整个文件的摘要代替 |
| READONLY_ARCHIVE | 单次封存目录，包含 sealed.json、review.json、identity.json、baseline.json、baseline 和 candidates，不应混用不同批次 |

从仓库根在 Bash 中配置。下列变量须事先设定，摘要为 64 位小写十六进制。要求与[合成检查](../../README.md)相同。若 Eigen 不在系统搜索路径，将 `-DML08_EIGEN="$EIGEN_INCLUDE"` 添加到数组。

```bash
set -eu
args=(-DCMAKE_BUILD_TYPE=Release -DML04_CALENDAR_DIR="$CAL_INCLUDE"
      -DML05_ROSTER_SHA256="$ROSTER_DIGEST" -DML05_NAV_SHA256="$NAV_DIGEST"
      -DML05_META_SHA256="$META_DIGEST" -DML05_COUNTS_SHA256="$COUNTS_DIGEST"
      -DML05_PRICE_SHA256="$PRICE_DIGEST" -DML05_BOND_SHA256="$BOND_DIGEST"
      -DML05_APPROVAL_SHA256="$APPROVAL_DIGEST" -DML05_APPROVAL_MS="$APPROVED_MS"
      -DML05_CAL_2025_SHA256="$CAL25" -DML05_CAL_2026_SHA256="$CAL26"
      -DML05_CAL_2027_SHA256="$CAL27")
build="$(mktemp -d)"
cmake -S research/service/reproduction/audit -B "$build" "${args[@]}"
cmake --build "$build" --target style-review-audit -j2
"$build/style-review-audit" "$READONLY_ARCHIVE" "$SIGNED_INPUT_DIGEST" "$SIGNED_SUMMARY_DIGEST"
```

程序按基金逐个重建配对、约束最小二乘权重、拟合质量和近优风格集合。比较时仅排除 id、hash、version 三个构建或运行身份字段，数值逐项相等才返回成功。它不为另一版本的构建身份背书。不同编译器、数学库或浮点运算差异可能导致核验失败，请先复原编译条件，不能通过调松精度宣称一致。要对照两次均已通过核验的结果，可执行下列只读命令。脚本不取代独立摘要与原件审核。

```bash
python3 -B research/service/reproduction/weekly/compare.py "$OLD_ARCHIVE" "$NEW_ARCHIVE"
```

## 当时的候选生成步骤

下列过程仅对原批准范围和实际签收周有效。按北京时间，只有 2026 年 12 月 28 日至 2027 年 1 月 3 日可以新建该次研究档与训练。程序没有指定伪时钟的选项。超出签收周仍可用上面的只读核验，或用同构建的 verify 检查旧档。禁止调整系统时钟来补签。

本地档案根目录 RESEARCH_ROOT 应包含经许可的以下私有材料。

- funds/monitor20260930 下的 100 只 LOF 与 100 只 ETF 原监控清单和抽样元数据、live 下的训练输入、覆盖记录、raw 中各份额的原件与接收时间。该特定研究档对完整历史基数有固定断言，不接受换样或后补行。
- indices/extra 下按标识分开的指数原件和既有接收证据，以及 v1/price、v1/bond 中已封存的收益表和清单。原先没有接收证明的历史端点只从这次读验时成立，不得还原成早期首见。
- CALENDAR_ROOT 下的 calendar 子目录含 approved.json 和逐年 JSON 文件。上述核验参数必须和本次原件一致。NEW_PRIVATE_DIR 使用全新的受限目录。

在前述 Bash 会话中另建本机研究程序。

```bash
local_build="$(mktemp -d)"
cmake -S research/service/reproduction/weekly -B "$local_build" "${args[@]}"
cmake --build "$local_build" --target style-week-review -j2
tool="$local_build/style-week-review"
"$tool" prepare "$RESEARCH_ROOT" "$NEW_PRIVATE_DIR" "$CALENDAR_ROOT"
```

独立记录并审核 prepare 返回的 input_sha256，再将 INPUT_DIGEST 设为该值。fit 从封存的输入建立本地候选。中断后只能用相同输入和相同构建恢复。verify 检查完整提交。若需要测试中断恢复，在原签收周内对同版本的副本使用 test_restore.py。临时目录必须与封存目录分开。

```bash
"$tool" fit "$NEW_PRIVATE_DIR" "$INPUT_DIGEST"
"$tool" verify "$NEW_PRIVATE_DIR" "$INPUT_DIGEST"
scratch="$(mktemp -d)"
python3 -B research/service/reproduction/weekly/test_restore.py \
  "$NEW_PRIVATE_DIR" "$INPUT_DIGEST" "$scratch" "$tool"
```

研究样本的 252 个收益日另需两个前序交易端点。8 个价格指数用当日收盘，4 个债券指数统一滞后一个交易日。缺点位不补零，非交易日披露保留日期，不并作下一交易日收益。每只基金至少 126 个有效配对才可拟合。持仓与场内成交价均不作训练特征。历史读入不产生首发标签，该候选始终不具备正式预测或对外发布资格。
