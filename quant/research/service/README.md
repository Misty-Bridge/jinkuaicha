# 估值服务与离线复现

本目录分成两条路径。日常服务将已获许可的收据、模型与只读快照分开处理。论文方法和回归验证在独立目录中执行，缺省只用合成输入。这里不包含数据供应、交易执行、用户服务、真实行情文件或已签发模型。正式使用需另行核实接收、衍生、显示和保存许可。

| 路径 | 作用 | 能否直接安装 |
| --- | --- | --- |
| [daily](daily/README.md) | C++20 按时点处理、周版本门禁和回环只读端 | 仅通过明确配置的正式构建 |
| selection | 选择、时间顺序与可复核账本的共用头 | 随服务编译 |
| [reproduction](reproduction/README.md) | 纯合成的跨周、选择性估值及中断恢复验证 | 无安装目标 |
| [reproduction/weekly](reproduction/weekly/README.md) | 对已有许可和历史档案的特定研究周做核验 | 无安装目标 |

## 最短离线检查

在仓库根运行。要求 Linux、带完整 C++20 日期与浮点解析支持的编译器、CMake 3.20+、Eigen 3.4、OpenSSL 3、nlohmann/json 和 Python 3.9+。请预先安装依赖。原生构建不会代为下载。仅模型和命令行测试无需 HTTP 库。

```sh
build="$(mktemp -d)"
cmake -S research/service/reproduction -B "$build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$build" -j2
ctest --test-dir "$build" --output-on-failure
```

若 Eigen 不在标准搜索路径中，加上 `-DML08_EIGEN="$EIGEN_INCLUDE"`，该目录应含 Eigen/Dense。上述检查依赖同仓 [模型](../model/model.cpp)、[选择器](../model/selective/selective.hpp) 和 [交易日辅助函数](../indices/cn_calendar.hpp)。数据和授权均为测试夹具，任何通过结果都不代表真实投资表现。

## 可复用组件及边界

优化和近优集合复用同仓 ML08，交易时段复用 ML10。外部仅使用项目既有的 [Eigen](https://gitlab.com/libeigen/eigen)（MPL-2.0）、[nlohmann/json](https://github.com/nlohmann/json)（MIT）、[OpenSSL](https://github.com/openssl/openssl)（Apache-2.0）及可选 [cpp-httplib](https://github.com/yhirose/cpp-httplib/tree/v0.26.0)（MIT）。使用系统提供的库，不内嵌第三方实现。目标兼容测试用 Eigen 3.4.0、nlohmann/json 3.10.5、OpenSSL 3.0.2 和 cpp-httplib 0.26.0。部署者须核实本地版本、许可及动态库兼容。

程序按构建范围、方法、源文件、模型接口、来源摘要和读头生成版本。任何参数、源码或依赖变动都应使用新目录并重新验收。公开的参数化程序与早先研究锁版拥有不同身份，不可继承研究时的业务授权。
