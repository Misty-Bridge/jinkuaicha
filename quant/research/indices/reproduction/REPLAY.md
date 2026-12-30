# 离线复核及版本约束

[基础检查](../README.md)只读合成数据，不需任何历史文件、认证或网络。完整历史结果另需获准使用的行情原件、版本化清单、原始签收记录和独立固定的摘要。获取今天的同名文件可能包含修订，不能据此声称复现历史首发。执行以下命令前先阅读[资料权利说明](../RIGHTS.md)。

## 独立校验记录

使用 `INDEX_REPLAY_LOCK` 指向仓外的本地 JSON 文件，`INDEX_REPLAY_SHA256` 是另行核实的该文件原始字节 SHA256，64 位小写十六进制。未设置、内容冲突、摘要缺失或形状错误都会中止相应步骤。授权判断必须由调用方负责。不能把对本次待验材料自行重新计算的摘要当成独立证明。

记录的 `schema` 必须为 `index.replay.lock.v1`。`sha256` 为对象，值是对应原文件的 SHA256 或已审核年度版本。`control` 是来自独立核对的十进制字符串对象。程序只要求所调用命令需要的键。完整记录不随源码发布。只要用合成数据演示，可运行 `python3 -B availability/synthetic.py "$CHECK"`，此脚本会自行构造临时数据和测试记录并清理，不写调用者的记录。

| 程序 | sha256 键和意义 |
|---|---|
| index_freeze | price_returns、total_returns、bond_returns 分别对应 extra/v1/price、total、bond 的 returns.csv。price_manifest、total_manifest、bond_manifest 分别对应同目录 manifest.json |
| index_lag_bonds | prior_manifest 对应 early-v3/manifest.json。日期合并及债券滞后只做一次 |
| index_freeze_s | prior_manifest、lag_manifest，后者对应 early-v3-lagBond1/manifest.json |
| index_freeze_sh | price_levels、bond_levels 分别对应 extra/v1/price 和 bond 的 levels.csv |
| verify_lag.py | prior_manifest、lag_returns、lag_clock，后两项对应滞后目录中的 price12_lagBond1.csv 和 bond_clock.csv |
| verify_s.py、verify_sh.py | holdout_manifest、shanghai_manifest 分别对应原 early-v3s 和 early-shanghai 的 manifest.json |
| checks/verify_cli.py | calendar_2026、calendar_2027 对应经签收的年度 version 字段，非年度文件字节摘要 |
| checks/verify_nontrading.py | 同上，另需 holdout_manifest |
| industry/verify_cni_monthly.py | price_manifest、cni_2020_listing、cni_2020_report、cni_2024_listing、cni_2024_report，分别为价格清单和两期目录页、工作簿 |
| industry/weights.py | sse50_table、sse50_cross、industry_2019，依次为成分事实转录、同册复核转录与 2019Q4.csv |

国证月报另使用 `control` 中的 `cni_2020_top_sum` 和 `cni_2024_top_sum`，单位是原表百分点。上证 50 使用 `sse50_total_pct`，同为原表百分点。两类输入均不得预归一化。表的日期与证据等级见[行业核对](industry/README.md)。

## 使用方式

在本目录运行，`DATA` 为本地研究资料根，`BUILD`、`CHECK` 为本目录和 availability 的构建目录，均需预先按[基础检查](../README.md)生成。环境中的 `REVIEWED_LOCK` 和 `REVIEWED_SHA256` 分别是外部提供的已核文件与独立摘要。每次使用新的 QA 子目录名称，任何已有输出都应保留。

```sh
set -eu
export INDEX_REPLAY_LOCK="$REVIEWED_LOCK"
export INDEX_REPLAY_SHA256="$REVIEWED_SHA256"
python3 -B availability/rebuild.py "$DATA" "$BUILD" "$CHECK" comparison-new
python3 -B availability/verify_screen.py "$DATA" "$CHECK/index_screen" screen-new
python3 -B availability/verify_lag.py "$DATA"
python3 -B availability/verify_s.py "$DATA"
python3 -B availability/verify_sh.py "$DATA"
python3 -B verify.py "$DATA/full"
```

`rebuild.py` 校验 raw 的原始归档，然后离线运行矩阵、交易时钟、商品及发行方解析。不命中网络。独立 Python 核对需要 NumPy、SciPy 和 pandas。行业资料验证另需 pdfplumber、pypdf、openpyxl。这些都不链接进入生产程序。

终端时间、真实采集时刻、服务器授予的权限和周版签发不能从资料缺口倒推出。未取得原件时，仅能重放合成测试和通用方法。交叉运行时，使用目标动态加载器及同一发行版的共享库。GB18030 解码还需匹配的系统 gconv 模块，跨系统可将 GCONV_PATH 指向目标模块目录。对所有测试同步检查退出码与输出字段。
