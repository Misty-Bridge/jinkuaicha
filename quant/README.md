# 基金和指数研究

此目录的五个模块有独立构建入口。网站查询与账号服务仍按[根目录说明](../README.md)构建，前端演示单独位于 [research/view](../research/view)。这些研究程序不会随根目录默认构建启动。没有附带历史数据、许可凭据、生产名单和部署授权。

## 首次离线验收

从完整源码根目录运行。要求 Linux、Bash、CMake 3.22 或更新版、C++20 编译器、Python 3.10 或更新版，以及 Eigen 3.4、OpenSSL 3、nlohmann-json、libcurl 和 PostgreSQL 的开发文件。先按[后端依赖](../backend/README.md)准备编译环境。Eigen 如装在自定义位置，设置 EIGEN_INCLUDE 至含 Eigen/Dense 的绝对目录。构建输出必须是仓外的新目录。

~~~bash
workspace="$(mktemp -d)"
bash quant/build.sh check "$workspace/check"
~~~

check 按项目串行配置、构建、运行合成用例。它验证基金签收与名单、日历和指数输入、三周模拟以及方向评估。服务使用 C5_SCOPE=paper，关闭可选 HTTP 读取器。此模式不需要任何站点的配置。各模块独立使用 CMake 缓存，防止同名目标冲突。下属说明里的 research/ 相对路径从 quant/ 出发。单独构建指数项目时须将 JKC_BACKEND_DIR 显式指定到根目录的 backend/，并将 ML04_CALENDAR_DIR 指定到 backend/calendar/。

## 日常 C++ 程序

具备已独立核准的名单摘要时，另行执行

~~~bash
bash quant/build.sh daily "$workspace/daily" "$ROSTER_DIGEST"
~~~

daily 只编译基金签收、名单核对、指数和汇率输入，以及 forward 模式的估值程序。它校验摘要格式，输入的来源和审核由调用方负责。不会自动安装、发起采集或接通任何接口。实际运行还需获授权的来源、已验证的交易日历、状态目录与隔离的写入权限。不得用测试摘要或 paper 结果替代。

## 科研方法与数据边界

~~~bash
bash quant/build.sh research "$workspace/research"
~~~

research 增加历史方法、模型、延迟反馈、方向评估、配对和统计检查，需要 NumPy、SciPy 和 pandas。此命令构建公开复现实验并执行合成检查。获取数据、重算特定历史结论和受限归档复核有各自的输入要求。工具不代为下载或授权。旧方法与可选独立参考实现的依赖见各模块说明。保留源码许可和外部依赖的许可声明，行情再分发权须单独确认。

| 模块 | 可单独查看的说明 |
| --- | --- |
| 基金 | [签收与名单](research/funds/runtime/README.md)、[离线重建](research/funds/replication/README.md) |
| 指数 | [受控增量](research/indices/daily/README.md)、[历史方法](research/indices/reproduction/README.md) |
| 模型 | [回归与估值](research/model/reproduction/README.md)、[残差预测](research/model/residual_forest/reproduction/README.md)、[延迟反馈](research/model/delayed_budget/README.md) |
| 估值服务 | [日常批次](research/service/daily/README.md)、[模拟方法](research/service/reproduction/README.md)、[受限归档](research/service/reproduction/weekly/README.md) |
| 评估 | [独立验证](research/evaluation/README.md)、[方向统计](research/evaluation/ex21/README.md)、[名单配对](research/evaluation/matching22/README.md) |

研究构建目录、合成输出和历史素材不进入后端发行包。
