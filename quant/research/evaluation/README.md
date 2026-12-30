# 基金估值与选择性回答的离线复核

本目录只提供科研程序及合成测试。约束最小二乘、稳定化估计和基准来自相邻的 model 模块，交易日期与指数输入校验来自 indices 模块。数据持有者需按使用许可另行准备本地输入。这里没有行情、基金名单、交易指令、预训练参数或生产凭据。

## 最小复验

从项目根目录进入 Linux 环境，需 CMake 3.20 以上、支持 C++20 和128位整数的 GCC 或 Clang，以及 Python 3.10 以上。关闭 Python 的优化选项，测试使用断言。命令使用全新构建目录，可以离线执行。

~~~bash
cmake -S research/evaluation -B build/eval -DCMAKE_BUILD_TYPE=Release
cmake --build build/eval -j2
ctest --test-dir build/eval --output-on-failure
~~~

第一个测试用合成数据检查输入时刻、标签缺失、误差校准及事后修改。第二个测试用小网格穷举和19维例子验证行业距离的上下界，另检查矛盾约束。它们不需要外部数据库或第三方 Python 包。

## 重新编译完整研究程序

确保同一项目含 research/model（含 reproduction/selective/adaptive.hpp、reproduction/model.hpp）和 research/indices，另需 Eigen3 和 OpenSSL 开发文件。CMake 通过标准搜索路径查找库。可用 CMAKE_PREFIX_PATH 指定本机前缀。

~~~bash
cmake -S research/evaluation -B build/replay -DCMAKE_BUILD_TYPE=Release -DEVALUATION_REPLAY=ON
cmake --build build/replay -j2
ctest --test-dir build/replay --output-on-failure
~~~

完整测试还会用临时生成的多基金日历，复核延迟披露、修订、同日异常、周版与每日校准、估计平价、缺价、基金日重复、跨期事件和同额排序。所有数据留在临时目录。测试数据使用人为编排的六位标识，与真实证券无关。

配置统计环境后可以补跑下面两项。参考版本为 NumPy 2.2.6、SciPy 1.15.3、pandas 2.3.3 和 scikit-learn 1.7.2。独立网络流复核另用 NetworkX 3.4.2。

~~~bash
PYTHONPATH=research/evaluation/selective python3 -B research/evaluation/selective/followup/test_s.py stats
python3 -B research/evaluation/industry_bounds.py test
~~~

## 对照研究程序

- roll 和 contrast 读取已授权的 nav.csv、returns.csv，要求显式传入两列空格分隔的代码与板别名单，例如在独立工作目录运行 contrast full list.txt。可另传单列指数标识文件。contrast 为固定支撑和脊项的无时间惩罚、个体惩罚等消融输出逐指数权重。simulation 产生已知真值的误差测试。risk.py 只验证固定活跃面下的风险公式。
- forecast09 用无场内交易价格的 codes.csv、nav.csv、指数收益和分组文件，按周训练、逐日计算估值、可见历史和拒答条件。在独立的输入目录内按顺序给出指数文件名前缀、新输出目录、从0开始的片号、总片数、开始日、末日、自然日披露延迟、辅助重复数及 daily 或 weekly。历史情景可用 price8 part-0 0 1 20230101 20241231 1 12 daily。日期格有缺失仍保留，周版先取最多252个格再筛可用观测，校准窗口保留最近126个已揭晓的内部误差，至少60个才给出分位数。
- 完成估值封存后，choose09 才读成交与原估计，rule_s 计算独立历史情景的误差倍数规则，scale_s 和 adapt_choose 用于事后诊断。选择封存后由 settle09 接收标签及冲突记录。selective/test_gate.py 和 selective/followup/test_s.py 展示了字段、时间和调用顺序。规模筛选程序 eval_screen、panel09 只在相同指数与净值口径下使用。
- selective/primary.py 与 selective/followup/diagnosis_s.py 保留原有年份、规模、共同样本、重复核验及输入哈希约束。前一时段的训练、交易和证据子目录置于相对路径 previous 下。必须先有可信清单和完整中间件，不能把脚本校验成功当成资料首发时间的证明。inference.py 提供日期整块重抽等统计计算。各研究批次以新空目录运行，避免覆盖先前结果。
- industry19/sector_bounds.cpp 计算两个分块质量画像所有可行补全之间的总变差距离范围。每行依次给任务名、维度、左侧块数、右侧块数、共同正整数分母，再给两侧各块的质量、下限和上限。精确字段顺序见 test_integer.py 的 pack 函数。独立核验 independent.py 需要 cases.txt、results.csv、prepared.sha、result.sha 和新建输出目录，分别用最大流、线性规划与混合整数规划复核。股票归类、单位换算和原始披露核验必须在独立的数据准备阶段完成。

所有示例均为研究情景，无法自动证明发布时间、交易可执行性或单次回答的正确概率。不同构建、编译器和浮点库可能产生不同模型版本标识。应将代码、输入、模型与结果一起重新签署，禁止复用旧签名。
