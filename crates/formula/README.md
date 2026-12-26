# jkc-formula

独立可选模块。02 的 server 合并 jkc_formula::router(pool)，编译开关以 server 清单为准。先准备 jkc_identity.accounts、sessions 和 03 认证接口，再在隔离库执行本库 schema.sql。模块不自动建表，不写身份表。读写均按 jkc_identity::authenticate 返回的 Principal.id 过滤，禁用、会话过期及无效身份沿用 03 返回码。无库返回 503。

## 路由

- GET、POST /api/v1/formulas 列表与创建。创建要求 name、expression，可选 description、sort_order、group_id。
- GET、PUT、DELETE /api/v1/formulas/{id} 读取、局部更新、删除。PUT 必须带 ?version=1 等当前版本，更新成功后加一。省略字段保留，description 和 group_id 传 null 可清除。
- GET、POST /api/v1/formulas/groups 列表和创建。组名必填，description 与 sort_order 可选。PUT、DELETE /api/v1/formulas/groups/{id} 修改和删除。删除组只将所属公式移出分组并增加版本。
- 统一 code、message、data。删除成功返回 data.deleted。资源缺失与跨用户操作均为 404，重名或版本冲突 409，语法、引用、数量或输入异常 422。请求体最大 16 KiB。每账户最多 10 条公式、100 个组，名称长度 1 到 100，描述最多 1000 字符。写操作按账户加事务级锁，提交前验证全部依赖。服务不会代改引用，删除或改名导致悬空引用时整笔回滚。

## 求值

纯 Rust engine::Program::compile 接受 (名称,表达式) 列表，evaluate 接收一行 JSON 字段，batch 接收至多 200 行，输出同序对象。未增加远程执行路由。可通过标识符引用同批其他公式，名称包含空格等非标识符字符时可单独显示。内建字段和函数不可重名，禁止循环引用和未知字段，所有分支都校验。FIELDS 对齐旧 fields.py 实际 24 个字段。

支持十进制数、负号、括号、加减乘除、%、**、六种比较及链式比较、条件 ? 真 : 假、真 if 条件 else 假、abs、min、max、round、ifnone。缺数、除零、超大幂及非有限结果传播 null，空条件取假分支，ifnone 可以回退。round 使用半偶舍入，位数为 -15 至 15 的整数。表达式最多 1000 字符、100 节点、解析递归至多 24 层，指数绝对值最多 1024。直接解析固定语法树，不动态执行代码。

## 本地验证

~~~powershell
. .\crates\server\rust-env.ps1
cargo test --locked -p jkc-formula -- --include-ignored
cargo clippy --locked -p jkc-formula --all-targets --no-deps -- -D warnings
~~~

集成测试只使用本地 127.0.0.1 的隔离 jkc_market 库，加载身份初始表和公式独立表，两个合成账号运行后清理本次测试记录，保留空表。默认 cargo test 不访问数据库。
