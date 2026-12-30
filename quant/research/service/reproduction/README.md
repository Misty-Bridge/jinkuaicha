# 纯本地方法复现

最短检查见[上一级说明](../README.md)。构建范围固定为 paper。程序只在显式运行时工作，测试时钟中任何虚构的权限、价格、披露或发布记录都不得用于正式状态。测试函数只会编入研究目标。保留不同版本的方法，用于复核当时定义，不依据结果切换主要结论。

## 核验项

- 选择器同时核验点估和方向，两者可以独立拒绝。点估门槛只接受净值及指数输入。方向还需要同一份额、同一时钟且有成交证据的有效场内价。
- 原始研究分数与严格策略各自记账。严格策略的距离为绝对对数价差的基点数，除以历史已知分位误差与 1 的较大者，严格大于 2 才考虑给方向，尚需通过数据和模型资格。经验倍数不等于单次准确率。策略没有最低回答配额。
- 只在内部保留主动拒绝的有效预测用于今后更新校准。首次标签按实际可见时点进入日级历史，同一经济日的后续更正不能给该日重复计分。历史回补不能被当成首发。周版只锁定风格反演和模型，不锁定逐日更新的校准带。
- 三周合成时间线覆盖四个时点、未发布、版本更新、撤销、更正、断电恢复、错序、过期和无报价。到期后不得把旧决定当作新决定。中断发生在提交前时，预备页不能自行生效。
- 样本量与可信度分开。方向错误、待核和已核按符号分别统计。日级主误差为绝对对数误差乘 10,000，单条有符号点误差、简单折溢价和统计比较使用不同定义。合成结果不进入论文实证样本。

## 扩展核验

从仓库根执行。独立临时目录须有足够空间，批量案例会生成 200 个合成基金与 126 个结算时点。命令结束后目录只保留本机夹具。

```sh
build="$(mktemp -d)"
work="$(mktemp -d)"
cmake -S research/service/reproduction -B "$build" \
  -DML05_ARCHIVED_METHODS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$build" -j2
ctest --test-dir "$build" --output-on-failure
"$build/daily/style-daily" volume "$work"
python3 -B research/service/reproduction/verify_contention.py "$build/daily/style-daily" "$build"
```

竞争检查依赖 Linux taskset，先运行一份，再在同一个 CPU 核上运行两份互不共享状态的批任务，输出每阶段墙钟时间、进程 CPU 和峰值 RSS。只检查正常准备与决策预算，机器负载会改变结果。不要把该检查当作真实生产吞吐量或存量数据库压力测试。

可选回环读取测试需要 pkg-config 和 cpp-httplib。另建干净构建目录并添加 `-DML05_READER=ON`。使用同一次构建先生成 volume，后执行下列命令。

```sh
python3 -B research/service/reproduction/verify_reader.py \
  "$build/daily/style-daily-reader" "$work/selection/public"
```

verify_assembly.py 是额外部署验收，需要提供相互匹配的三个模块构建、已审交易日资料和本机有权使用的监控名单。可用 --help 查看选项。普通合并测试须用 --calendar-sha256 固定 pins.json 的已审字节摘要。--synthetic-week 必须与 --boxed 和用 --calendar-sha256 提供的 approved.json 独立核准摘要一同使用，采用临时隔离根，除了审批日历和名单结构之外的测试数值均为合成，不接任何生产服务。它不能代替供应证据或生产验收。

## 跨年验证

启用 ML05_ARCHIVED_METHODS 后，year-transition 用同仓交易日函数和合成输入验证从 2026 年末到 2027 年首周的切换，覆盖周末签发窗口、尾部缺口、四个决策点与逐版撤回。默认不加载真实审批文件。需要另外核验三份独立批准的日历时，按[研究周说明](weekly/README.md)配置日历变量，并在上述构建配置中加入 `-DML04_CALENDAR_DIR="$CAL_INCLUDE"`。额外检查只读取日历并在临时目录生成合成模型。

```sh
"$build/clock-check" "$(mktemp -d)" "$CALENDAR_ROOT" "$CAL25" "$CAL26" "$CAL27"
```

## 较早方法

启用 ML05_ARCHIVED_METHODS 时，earlier-formal 只编译隔离模拟分支，earlier-shadow 的 test 子命令验证历史时序。earlier-replay 和 earlier-expanded 留作输入格式兼容与方法核查，不参与日常服务，也不附带任何原始样本。复现实证统计请使用相应模型和评价模块中事前锁定的程序与协议。
