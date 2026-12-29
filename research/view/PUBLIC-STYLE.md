# 金快查 · 持仓风格与估值的公开研究示例

本页单独构建到 `/style/`，用于解释风格估算和选择性回答。所有基金、持仓风格、报价、净值和核对序列均为合成案例。`paper.json` 是 C++ 纸面校验分支输出的固定测试投影，只有模拟代码 940000–940011。另列的历史检验是研究汇总，不能解释为任一基金的预测成功概率，也不构成交易建议。本页不提供实时估算、登录或交易。

## 重建

在 `research/view/` 内执行以下命令。核对环境为 Node.js 24.15.0、npm 11.12.1，依赖锁定在 `package-lock.json`。离线安装需要本机已备齐对应平台的 npm 缓存。根包的通用构建、测试脚本不用于此页。

```sh
npm ci --offline --ignore-scripts --no-audit --no-fund
npm exec --offline -- tsc -p daily
node daily/build-demo.mjs paper.json
```

构建器校验案例的策略、数量和标识。浏览器端使用同一数据契约再次检查。使用其他数据会改变展示内容和构建摘要，请勿代入行情原文或私有快照。

| 相对路径 | SHA-256 |
| --- | --- |
| `paper.json` | `07c7dfd6ca67a9e44e24978b82a5555b68d73099ca67ce172f9a367694d2758d` |
| `daily/demo/dist/index.html` | `93c3ac08bd5b0bc58745b9dac0a155c495f52e122f4ae511af8c28bdaa0c40cd` |
| `daily/demo/dist/assets/index-C9QuRtiK.css` | `dc8ea2c88b884f0fae1f0bb11e194cd5d1554b766e1d5a2424f4118196411312` |
| `daily/demo/dist/assets/index-DxaFa1H0.js` | `2c6d63ced2ceae2c0948efeb4cc91f612558f54f8c115ae3c5fa82a66cfd74e5` |

## 本地验收

浏览器回归使用已安装的 Chrome，仅在测试时打开本机回环端口。检查五档宽度、键盘搜索、七个快捷场景、十二只模拟基金、折溢价方向分组、误差图表、断网切换、可访问性、网络请求和浏览器存储。另可生成单文件供离线查看。示例输出目录应放在站点资源之外。

```sh
node daily/test-demo.mjs daily/demo/dist ../style-check
node daily/standalone.mjs daily/demo/dist ../style-check/offline.html
```

## 静态接入

仅将 `daily/demo/dist/` 内三件产物放到站点的 `style/` 子目录，保留 `assets/` 层级。无需新增接口、运行时参数、外部字体或脚本。不要把源码、单文件、测试输入、截图和依赖目录发布到站点。核对站点原有页面、资源、导航、服务工作线程及已有路由无改动，`/style/` 可独立访问且不被首页回退截获。回退到接入前的静态版本即可撤下此页。
