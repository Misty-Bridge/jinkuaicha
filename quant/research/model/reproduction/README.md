# 单纯形回归与选择性估值的离线复现

本目录用可重建的合成输入验证数值求解、可见性、主动放弃、同额比较和配对缺失界。真实基金名单、行情、披露、权重、结果及凭据均未随附。合成测试只能验证算法和实现，不能据此推断市场表现。

## 最短复验

从含 `research/model` 的目录执行。需要带 C++20、浮点 `std::from_chars` 和日历支持的工具链，建议 Linux、GCC 13 以上、CMake 3.20 以上、Eigen 3.4、OpenSSL 3 开发包。研究测试另建议 Python 3.10 以上，仅用标准库。构建和测试均不下载资源。

```sh
cmake -S research/model -B build/model -DCMAKE_BUILD_TYPE=Release
cmake --build build/model -j2
cmake -S research/model/reproduction -B build/repro -DCMAKE_BUILD_TYPE=Release
cmake --build build/repro -j2
ctest --test-dir build/repro --output-on-failure
build/repro/demo
```

生产构建只生成 `ml08` 库，可以单独取 `CMakeLists.txt`、`model.cpp`、`model.hpp` 和 `selective/selective.hpp`。研究构建通过 `add_subdirectory` 引用同一库，需保留父目录。若头文件位于自定义位置，两次配置时分别追加 `-DML08_EIGEN="$EIGEN3_INCLUDE_DIR" -DOPENSSL_ROOT_DIR="$OPENSSL_ROOT_DIR"`。前者应指向内含 `Eigen/Dense` 的目录，后者应指向 OpenSSL 安装前缀。

带 Python 时默认 16 项测试，缺 Python 时运行 13 项 C++ 测试并跳过有理数核验、周更对表和合成回放。示例会显示两列合成估计、近优区间及 `history_short`，内部可估时也必须检查是否允许输出。勿采用 `-ffast-math`，保留源文件 LF 换行。编译器、数学库、指令集和编译选项均可能改变近并列决策。

## 输入、输出与版本

- `ml08::train` 只接收按经济日严格递增的净值收益与固定列序的指数收益。`Row{end,visible,y,x}` 的时间须可比较，`end <= visible <= release`。默认截取截至 `release` 的最后 252 行，再过滤未解锁或无效行，至少需 126 行。缺失的经济日、份额调整、可得性与列序需由调用方核实。
- `ml08::train_controls` 同时提供固定 CLS、非负 Lasso 选列后重估、EWLS、组级时序稳定化和同支撑消融。模型使用 Eigen 矩阵运算及本模块的约束求解，单独记录训练、交叉验证和收敛失败。正相关连通分组允许链式合并，不能将组标签当作跨周固定身份。共线时权重可以不唯一。
- `ml08::predict` 接收上一可得净值、指数向量及已核实的分红和拆分参数，生效区间为 `[release, until)`。`approx` 含内外界，`point` 仅有点值，`anchor` 或 `unavailable` 表示降级。近优宽度刻画模型解的多重性，不能解释为概率保证。
- `ml08::selective` 按当时已解锁的历史校准，包括内部有效但曾放弃的预测。误差单位是绝对对数差乘 10000。点值规则 `nav_score` 无场内价参数，方向规则 `score` 另需有效价格。`top` 只用于同等答量的离线比较。时钟证据、交易资格、政策版本和发布审核仍由调用链负责。
- 周版标识绑定核心源码、构建定义、样本、参数与拟合结果。`series` 应绑定基金和有序特征口径。若使用直接编译的无版本代码，不能复用 CMake 版本。选择器、数据授权及编译环境应另行登记。仅携带权重的文件无法恢复近优界。

`build/repro/ml08_week SERIES RELEASE UNTIL P [PREVIOUS]` 从标准输入逐行读取空格分隔的 `end visible y x1 ... xP`。`PREVIOUS` 为相同序列的上一份完整标准输出，其终点须等于本次起点。返回 0 表示 CLS 成功，2 表示参数或格式错误，3 表示 CLS 不可用。各拟合器状态须分开检查。运行下列指令可保存合成逐例摘要，另加 `--reference OTHER_CLI` 可交叉核验另一个构建，比较时仅归一成功输出首行的版本字段。

```sh
python3 -B research/model/reproduction/weekly_parity.py build/repro/ml08_week --out build/weekly.json
```

## 回放与审计

将结果写入一个尚不存在的新目录。省略 `--out` 时只用临时目录。

```sh
python3 -B research/model/reproduction/synthetic.py \
  build/repro/synthetic_panel build/repro/nav_policy/nav_replay \
  build/repro/nav_policy/nav_measure build/repro/crossed/cross_choose \
  build/repro/crossed/cross_score --out build/synthetic
```

`synthetic_panel.cpp` 生成 12 个虚构标识、每个窗口主题 199 个工作日。日历只作传输键，人工设定的周版及可见时点不代表实际发布。此回放从合成的内部预测起步，周更训练另由 `weekly_parity.py` 检验。`nav` 目录仅含估值输入，`cross` 目录另有合成价格。两者先写预测和历史，锁定回答后才生成结算文件。用途如下。

| 入口 | 离线复核内容 |
| --- | --- |
| `nav/score/summary.csv` | 估值覆盖、拒答、回退、误差和区间会计恒等式，共 870 行 |
| `cross/score/contrasts.csv` | 点估计与选取规则交叉替换，比较两种替换顺序并共享未知标签 |
| `cross/score/daily.csv` | 逐日分解、同额样本和缺失端点 |
| `selective` | 单纯形上确界、内见证、投影外界、平价、并列及边界反例 |
| `timing` | 固定基金、日期或月份的局部比较及已知误差极值诊断 |
| `simulation` | 已知真值下的风险分解与完整滚动拟合压力情形 |

合成块抽样使用种子 20261230，每块 20 日，4999 次。合成面板与真实市场面板的随机数实现、日历和数据来源不可混用。对各自已答样本、共同机会和未答回退后的结果应分别解释。缺少结算的回答没有被填作零误差。

## 可选的模拟与独立数值参照

Linux 下可另外编译预设模拟与逐案离线参考解。完整路径模拟需比单元测试更多时间。请指定新建且为空的输出目录。

```sh
cmake --build build/repro --target sim_face sim_paths oracle blind_planes -j2
mkdir build/face build/paths
build/repro/sim_face build/face
build/repro/sim_paths build/paths
```

`sim_face` 在固定最优面上核验风险阈值。`sim_paths` 在漂移、跳变、相关性、噪声、短窗和延迟情景中重跑嵌套选参。两者回答同一机制的不同方面。`oracle` 和 `blind_planes` 为独立诊断可执行文件，读取专用逐案输入，其格式见相应源文件及 `selective/convert.py`。研究目录的 `model.cpp` 只为这两个离线程序转接实现，勿将它重复链接到主库。

可选 `cs_ref` 使用 [confseq](https://github.com/gostevehoward/confseq/tree/c08c6a66f77fbb2797c4d54e8b226fe8c42a5b67) 的双侧正态混合界。需另备该版本 `uniform_boundaries.h` 和 Boost 头文件。配置研究构建时追加 `-DWITH_CONFSEQ=ON -DCONFSEQ_DIR="$CONFSEQ_DIR" -DBOOST_INCLUDE="$BOOST_INCLUDE"`。CMake 核验头文件 SHA256。标准输入为按序号递增的 `seq k m e0 e1 h0 h1`，分别表示日序、答量、每侧替换数、两侧已知错误及两侧未核数。六路归并要求先前标签已按协议封结。该参照不保证未来准确率。

## 方法与依赖

风格分析参见 [Sharpe 的收益风格分析](https://doi.org/10.3905/jpm.1992.409394)。本实现自行编写模拟、约束回归、校准和统计核验代码，复用 [Eigen 3.4](https://gitlab.com/libeigen/eigen/-/tree/3.4.0) 的稠密线性代数和 [OpenSSL](https://github.com/openssl/openssl) 的 SHA256。外部依赖均由本地工具链提供，没有附带第三方头文件或二进制。Eigen 常用核心头文件采用 MPL 2.0，OpenSSL 3 采用 Apache 2.0，confseq 采用 MIT，Boost 采用 Boost Software License 1.0。若分发依赖或构建产物，须核对实际版本、所用组件及相应许可。
