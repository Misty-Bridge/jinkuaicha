# 选择性方向预测的离线核验

本例演示在预先确定的估计和方向上检查等额比较、未核标签与评估分母。所有数据均由本目录的生成器按固定规则构造。日期只取模拟工作日，不对应交易日历。合成代码、价格、净值、标签、分组和概率没有现实含义。程序不读取私有项目文件，不训练模型，不连接服务。

## 最小复验

在本目录运行。需要支持 C++20 的编译器、CMake 3.16 或更高版本、Python 3.10 或更高版本。最小测试只用 Python 标准库。下例适合 Linux 单配置生成器，使用支持日历和浮点 from_chars 的 C++ 标准库。

~~~bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
ctest --test-dir build --output-on-failure
~~~

前三项测试分别检查历史窗口、同分和数值边界，事件反例，以及无价格与方向分开的结算。默认使用临时目录。若希望保留输出，选择不存在的新目录。

~~~bash
python3 -B demo.py ./build/audit_c ./build/audit_d --keep results
~~~

20 个模拟对象各有 48 个日期，共 960 个候选格。两个重叠组分别排序，共 1,632 个组内格。预期四套可核方向数依次为 710、632、682、606，可核估值数为 828、744、794、714。无成交不阻断估值验证，预估平价不参与正负判断，真实平价会让已给出的正负方向算错。测试要求严格掩码正好是两个单项掩码的交集。

## 带统计的复验

使用已经安装 NumPy、pandas 和 SciPy 的 Python 环境。测试时 Linux 为 GCC 15.2、Python 3.14.4、NumPy 2.3.5、pandas 2.3.3、SciPy 1.16.3。原统计环境为 Python 3.10.4、NumPy 2.2.6、pandas 2.3.3、SciPy 1.15.3。多套 Python 时可指定 CMake 的 Python3_EXECUTABLE。无需下载数据，所有报告均从人工样本重新生成。

~~~bash
cmake -S . -B build-stats -DCMAKE_BUILD_TYPE=Release -DVERIFY_STATISTICS=ON
cmake --build build-stats -j2
ctest --test-dir build-stats --output-on-failure
python3 -B demo.py ./build-stats/audit_c ./build-stats/audit_d --all-masks --keep reports-demo
~~~

选项 --statistics 只对主情景运行完整统计，--all-masks 对四种口径均运行，并核对名额、抽签及共同标签。命令写入的新目录包含模拟数据和报告，请勿提交生成物。统计脚本默认写逐格交换表和分组表，用于本地复核。演示仅验证算术和数据边界，不能复原任何历史表现。

## 设计要点

1. fixture21.py 生成假想点估计、已解锁残差、两侧各 18 个网格概率以及独立的价格与标签输入。应用程序侧的十进制接口在这里以独立的 decimal.hpp 替代。它先按原始十进制判断符号，再计算对数距离。该适配不含线上服务代码。
2. audit_c 对同日同板合格项排序。Z 为离平价绝对对数距离除以近期误差尺度，T 为本对象单侧历史尾频，G 为按方向和 Z 插值的分布分数，W 为 T 和 G 的等权平均。相同值按六位模拟代码升序。板内少于五项时不设名额。其余取 Z 严格大于 2 的数量，另报五分之一向下取整。无配额策略独立计算，不要求至少五项。
3. prepare_d.py 在合成核查表上建立同码代理、来源缺证排除、未解释变动排除和二者联合四个情景。固定选择后，audit_d 分别从无价输入计算 36 个目标的 Brier 损失，从已选方向核验误判。事件区间左开右闭，标签缺失保持未知。
4. inference21.py 与 summary21.py 每日先合两板，再按有效日等权。主对照取三种方法都有已核回答的日期。完整名额界用共同未知标签的有符号选择差。主时间块长度 20，另取 5、10、40。块不循环，各长度重新设置固定种子 20261230，逐行抽取 9,999 次。一次没有有效日即停止对应推断。两个基准须同时达到观察差和最坏差的预设正值要求。
5. verify_c.py、verify_d.py 和 verify_report.py 独立复算时钟、分布插值、十进制方向和重抽端点。test_inference21.py 穷举小面板的未知补全。audit_masks.py 比较四种口径。报告中的缺失单元格不能按零解释。
6. 重点输出在 reports/main。primary.json 和 primary_intervals.csv 给出联合判定与区间，contrasts.csv 给出交换与缺失界，brier_summary.csv 汇总估值任务。各组 policies、bins、groups、gaps 分别列方法、分箱、层内结果和缺口。程序不把风险门槛解释为准确率承诺。

## 依赖和范围

使用 C++ 与 Python 标准库。可选统计依赖为 NumPy、pandas、SciPy，按各自的许可独立安装。本目录不附带第三方软件源代码、应用模型、数据供应商内容、下载工具、真实记录、训练权重或可执行文件。所有命令都可以在依赖已安装的断网环境执行。
