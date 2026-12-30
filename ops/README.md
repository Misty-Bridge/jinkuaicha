# C++20 构建与操作

适用于 Linux x86-64。Windows 开发请在 WSL2 内使用 Linux 编译环境。先按[后端依赖](../backend/README.md)准备工具链和测试依赖，阅读[运行边界](../contracts/runtime.md)。仓库根目录提供只读行情的默认构建，运行时的托管、服务用户、数据库凭据和入口放行都在构建之外。

## 先做本地验证

~~~bash
bash backend/tools/verify-offline.sh
~~~

这条命令重建三种后端配置并运行临时 PG14、Redis、HTTP 与任务回归。测试环境须能在回环启动隔离进程。示例中的数据库只能是合成测试库。不要让验收脚本连接已有业务库。要同时运行根目录探针测试，可用另一个干净构建目录。

~~~bash
build="$(mktemp -d)"
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DJKC_TEST_PRIVATE_SERVICES=ON
cmake --build "$build" --parallel 1
ctest --test-dir "$build" --no-tests=error --output-on-failure -j1
~~~

## 按角色创建新目录

[make-release.sh](cpp/make-release.sh) 默认单任务编译，只生成指定角色的程序、检查工具和必要说明。目标必须在源码树外且尚未存在。构建脚本不安装系统软件、不启动应用或连接数据库。

~~~bash
out="$(mktemp -d)"
bash ops/cpp/make-release.sh market "$out/market"
~~~

|参数|主程序|说明|
|---|---|---|
|market|jkc_server|仅公开行情路由，带 jkc_probe|
|identity|jkc_server|仅身份路由，带 jkc_probe|
|modules|jkc_server|来自 full，必须配 `JKC_ROLE=modules` 并核对三库，带 jkc_probe|
|archive|jkc_archive|历史归档的只读预演及经审批的修订|
|worker|jkc_worker|带日历守卫的采集写者，启用另需接管证明|
|calendar|jkc_calendar|验证、预览与独立授权的日历同步|
|identity-import|jkc_identity_import|隔离的账号迁入程序|
|mail|jkc_mail|独立投递程序，生产须有明确投递授权|

构建工具默认从 `/usr/share` 取发行版版权文件。使用其他安装方式时通过 `JKC_NOTICE_ROOT` 指向在构建机上按同一布局准备的绝对路径。至少需要 `doc/nlohmann-json3-dev/copyright`。HTTP 包另需 `doc/libcpp-httplib-dev/copyright`，worker 和 calendar 另需 `doc/libgumbo-dev/copyright` 与 `common-licenses/Apache-2.0`。必须来自实际使用的版本。程序只带本项目与所列直接依赖的说明，动态系统库需独立安装和核准。分发前另核链接方式及相应许可。

## 独立验证

从经过核对的构建回执中另取 `SHA256SUMS` 文件本身的摘要，设置为 `TRUSTED_SHA256`。不要把待验目录中的文件自行重算后作为信任根。

~~~bash
bash ops/cpp/check-release.sh market "$out/market" "${TRUSTED_SHA256:?}"
python3 -I -B ops/cpp/test-release.py market "$out/market" "$TRUSTED_SHA256"
python3 -I -B ops/cpp/test-probe.py "$out/market/jkc_probe"
~~~

[check-release.sh](cpp/check-release.sh) 不执行被检程序，检查角色、文件集合、摘要、执行位、x86-64 与 glibc 下限。另核 `ELF.txt`、系统上的 libstdc++、libpq、OpenSSL 等实际动态依赖，再在同发行版隔离环境中启动验证。后两项脚本仅用于测试机。打包的角色名不能代替服务端权限检查。

[只读探针](cpp/probe.cpp) 只允许本机回环端口。按顺序核对存活、就绪和 API 健康，不传 Cookie 或凭据。market 可额外以 600、2400 页长检查两板是否一次完整返回、代码唯一、类型和时点正确。如果单板超过该容量，探针会失败，须先重新评估客户端兼容性。探针不会修改数据或打印响应正文。只有已获授权的本机测试服务才执行下例。

~~~bash
"$out/market/jkc_probe" market 18088 --boards
~~~

[只读服务样例](cpp/market.service.example) 不会自行启用。部署前另设专用无特权用户、只读行情连接、受信任目录与运行时资源限制。该示例不建立数据库、反向代理或任何调度任务。

## 上线与撤回条件

1. 记录提交、源码和发布清单摘要、构建选项、ABI、角色与旧版本恢复方法。备份须在独立库实际还原并核对。按授权窗口核实可用内存、IO、连接、锁、日志容量和退出方式。
2. 先让只读进程在独立回环端口验证。检查两板、跨日、明细、权限、JSON 和历史口径。先验冷启动，再测热缓存。拒绝用热缓存或存活页掩盖超时。身份及模块单独验证，默认不启用邮件、管理写和外部通知。
3. 按[同源入口](../contracts/origin.md)逐类分流。写者单独交接，须有原任务证据和独占权。已有库不重放初始化 DDL。任何切换先通过对应角色的授权、业务与故障测试。
4. 读端可回切已验证的旧地址。写者切换失败先停新写，保留回执和新数据并确认无在途处理。核对旧端是否可以按最新业务状态安全恢复，禁止双写。不要为恢复程序版本而回滚已确认的行情或账户数据。

`ops/cpp/` 以外的旧服务脚本及目录现仅供兼容核对。旧命令、配置和发布验证器见[固定历史手册](https://github.com/Misty-Bridge/jinkuaicha/blob/526dc04b70307d70d943a310678be6ede90f94ae/ops/README.md)，不要用作当前 C++ 的生产入口。
