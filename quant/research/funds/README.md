# 基金研究输入与签收程序

这个目录支持两项独立工作。研究人员可在离线环境里重建日净值、核验权息、整理交易日行情和检查持仓的可识别范围。服务端可用单独的 C++20 程序核验名单和逐批签收已获授权的数据。两个目录不相互读取数据。

## 最小离线复验

在 Linux 下进入本目录，预装 CMake 3.20 或更新版本、支持 C++20 日历的编译器、OpenSSL 3 的开发文件、nlohmann/json 3.9 或更新版本和 Python 3.10 或更新版本。测试使用 Python 标准库和临时合成数据。请启用 Python 断言，构建前清空 PYTHONOPTIMIZE。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

默认配置仅生成离线研究工具和试验程序，不调用行情服务。可单独以 runtime 或 replication 作为 CMake 源目录。安装生产程序的额外条件见 [签收模块](runtime/README.md)，原始输入布局和离线命令见 [研究复现](replication/README.md)。

## 结果如何解释

- 历史净值披露的代理时钟和原文版本的实际签收时间必须分列。时序回放由调用者逐日解锁，在收盘当日不能提前使用当天净值。
- 训练输入仅限单只基金既往已知净值和独立的指数输入。交易价格、权息事后证据、现存名单和持仓须在相应阶段单独访问。研究程序不产生交易建议。
- 数据、真实名单、实际日历审批、授权文件、现场配置和已运行的输出均不附带。离线测试可复核算法和接口。重现实证数值还需另行取得相同的授权原件、版本、截止时刻和完整交易日历。

## 依赖与资料边界

程序直接依赖 [nlohmann/json](https://github.com/nlohmann/json)（测试版本 3.11.3，MIT）与 [OpenSSL](https://github.com/openssl/openssl)（3.x，Apache-2.0）。可选 HTTP 构建链接 [libcurl](https://curl.se/libcurl/)（curl license）。测试依赖 Python 标准库。独立行情重放可选用 [AKShare](https://github.com/akfamily/akshare) 1.18.56（MIT，发行包版号，未核验对应提交）。持仓候选适配参考其 stock_report_fund_hold_detail 的公开字段约定。没有随附第三方库源码、解码程序、行情原文或报告正文。

软件许可与数据使用权限分开核验。访问、保存、加工、展示及分发资料前，请逐项确认来源允许的范围和频率。数据源限制、拒绝和限流需要停用相应通道。构建成功、数据可读或存在 URL 都不能证明具有再发布、商业使用或在线衍生展示权。
