# 跨基金条件误差尾频

本模块接收已完成时钟和份额审计的内部净值估计与同一基金此前已揭晓的配对误差统计。拟合和原生读出均不接收场内价、交易量、持仓、行业、基金类型或方向对错。基金代码只做对齐键。模型输出为标准化净值误差的 36 个单侧尾频。它没有使用当前成交价，不能解释为看到该价格后方向错误的概率。

## 使用

C++20，建议 Linux、GCC 13 以上、CMake 3.20 以上及 OpenSSL 3 开发包。直接构建本目录可运行内置的无数据测试。上层 `add_subdirectory` 后只暴露 `rf21` 库，链接 `OpenSSL::Crypto`。Python 3.10 以上只供附加离线验收。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

```cpp
#include "forest.hpp"
auto forest = rf21::Forest::load(path, trusted_sha256);
rf21::Fields f{q, qh, mae, log_low, log_high, q_n, lag, cls, anchor, plus, minus};
auto conditional = forest.predict(f);
auto unconditional = forest.unconditional();
```

`q, qh, mae, log_low, log_high, plus, minus` 均为基点。`q_n` 为 60 至 126。`lag` 为原开市日序差 1 至 5。`cls` 和 `anchor` 为正且同单位。历史揭晓次序、同一时点、同一经济日去重、有效模型身份、交易资格、分红拆分与截止时钟由上层在调用前独立核验。不能用缺失填零。数据不足时不得发布猜测结果。

```sh
build/rf21_apply MODEL.txt TRUSTED_SHA256 marks.csv new-tails.csv
build/rf21_apply MODEL.txt TRUSTED_SHA256 --mean
```

输入允许原始纯估值表头（见 `csv.hpp`）或以下精简格式。用简单 ASCII 数值、逗号分隔、无引号。六位代码，日期 YYYYMMDD，完整保留 double 十进制往返精度。示例全为逻辑测试值。

```csv
date,code,reason,q,qh,mae,log_low,log_high,q_n,lag,cls,anchor,plus,minus
20230103,000001,ok,15,25,7,-19,16,60,1,1.003,1,8,3
```

输出为 `date,code,status,p0,...,p35`。原行序不变。`ok` 给出完整 36 个值，`source_invalid`、`history_short`、`feature_invalid` 均保留行并将 36 个输出留空。非预期表头、重复日期代码、签名不符、模型不合法或写入失败会中止整批。命令行要求新路径，失败留下的 `.partial` 不得读作结果。无条件均值为 `--mean` 输出的单行 36 项。

## 算法和单位

令 `Q=max(q,1)`，`d=10000 log(cls/anchor)`，输入按以下固定次序先以双精度计算、再转成 binary32。

```text
log(Q), q/Q, log(1+qh), mae/Q, log_low/Q, log_high/Q, q_n/126,
lag, d, d/Q, abs(d)/Q, plus/Q, minus/Q
```

目标由 `Y=10000 log(realized/cls)/Q` 生成。正尾 `Y>=a` 在前，负尾 `-Y>=a` 在后。每侧顺序为 `0, .125, .25, .5, .75, 1, 1.25, 1.5, 2, 2.5, 3, 4, 6, 8, 12, 16, 32, 64`。零残差同时命中两侧零阈值。两侧分别检查非增性，小于 1e-12 的正偏差作累计最小值修复，达到该量级时拒绝异常输出。

模型固定后，另一个已获许可的决策步骤可调用 `rf21::interpolate(conditional, sign, z)`。`sign` 必须为 +1 或 −1，`z` 是有限非负的绝对对数距离除以 Q。恰等格点用原值，大于 64 取末值。中间为 `a+(b-a)*((z-z0)/(z1-z0))`。原估值平价不能赋予正负方向。市场价格、排名、实际判定和损失计量在本模块之外完成。

## 离线训练和审计

仅限已获授权、经过时钟检查且锁定的历史样本。样本、名册、真实模型和真实结果均未随附。`prepare.cpp` 描述历史估值与净值账的输入模式和严格筛选顺序。任何实际训练前应核验来源和训练集摘要。离线工具保留逐项筛选及特征，不根据成交资格删行。训练中的次自然日 08:00 解锁只是一项历史情景假设。未能独立核验真实可见性时不得声称当日可交易。

- 研究准备器从输入根的 `price8/part-0..11/estimates.csv`、`lock02/evidence/calendar.csv` 及 `lock02/training/nav.csv` 读取，以日期和代码升序生成 `train.csv`。只在 2021–2023 的原 200 项设计上构造训练集。配置、历史顺序、预定日期与模拟时钟见 `prepare.cpp`。
- `fit_offline.py` 需要 [scikit-learn 1.7.2](https://scikit-learn.org/1.7/modules/generated/sklearn.ensemble.ExtraTreesRegressor.html)、NumPy、threadpoolctl 及对应的本机依赖。64 棵 ExtraTrees，平方损失，最大深度 8，叶最少 256，候选特征数 9，无自助抽样，单线程，种子 20261230。`--verify-only` 独立复核特征和 36 个二元目标，不拟合。
- 训练完成后 `forest.txt` 首行给出格式版本、超参数和样本量，`GRID` 定义格点，`MEAN` 给出全样本无条件均值。每个 `TREE` 按序列出 `N 节点号 人数 特征号 阈值 左孩子 右孩子` 或 `L 节点号 人数 36项均值`，末行 `END`。节点阈值与叶均值按 17 位有效数字导出，读回 double。遍历时比较 `double(x32)<=threshold64`，按树序相加除以 64。源文件是普通文本，不加载任何序列化可执行对象。
- `rf21_replay` 将读出与原 sklearn 全行及阈值邻域做逐位核对。`verify_nodes.py` 独立检查每个叶的样本量和 36 项均值。`check_cli.py` 只用人工设定的两叶树覆盖命令行协议和异常处理。只需 C++ 和 OpenSSL 的实际运算不依赖 Python。

训练器使用已安装的 scikit-learn（BSD 3-Clause）与 NumPy（BSD 3-Clause），原生库只使用 OpenSSL 的 SHA256（OpenSSL 3 采用 Apache 2.0）。未打包这些依赖的源码或二进制。版本及运行环境应与训练记录一同核验。请勿使用快速浮点重排。
