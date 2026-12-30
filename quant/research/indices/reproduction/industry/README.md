# 事后行业核对与数据边界

仅供行业暴露的事后检验。程序不访问网络，不读基金持仓、基金价格、估值误差或模型输出。训练和选样均不使用这个目录。

| 对应期 | 证监会公告 | 股票代码数 | 最早纳入日期情景 |
| --- | --- | ---: | --- |
| 2020-06-30 | [2020-07-14](https://www.csrc.gov.cn/csrc/c100103/c1451994/content.shtml) | 3,878 | 2020-07-15 |
| 2020-09-30 | [2020-11-05](https://www.csrc.gov.cn/csrc/c100103/c1447171/content.shtml) | 4,025 | 2020-11-06 |

两套文件按整季选择，保持退市和新上市代码的缺失。季末 2020-09-30 能按公告日追溯到二季度表，三季度表只能另列晚披露的回溯检验。公告缺时分秒，表中 after_announcement_day 指公告日后的第一个自然日。日期约定不证明原始发布瞬间或历史文件从未改动。

## 重建与核验

将两季原表 PDF 与 2012 年第 10 期证监会公报放在独立资料目录，使用下载时封存的原始请求回执。文件名分别为 2020Q2.pdf、2020Q3.pdf、201210.pdf，回执同名加 -attempt1.json。预期 URL 和 SHA256 均固定在脚本中。对当前版本只要正文或样式变化就应另立版本，禁止覆盖旧目录。

```sh
python -X utf8 prepare_2020.py "$DATA/industry/raw" "$DATA/industry/new-review"
```

公开版用 [pdfplumber 0.11.7](https://pypi.org/project/pdfplumber/0.11.7/) 的表格边界提取与 [pypdf](https://github.com/py-pdf/pypdf) 文本顺序交叉核对 189 页、7,903 个六位代码及每个二位大类边界。两者均为发行包，实际版本保存在 manifest.json。前者按 [MIT](https://github.com/jsvine/pdfplumber/blob/v0.11.7/LICENSE.txt)，后者按 [BSD-3-Clause](https://github.com/py-pdf/pypdf/blob/main/LICENSE)，只用于研究资料本地复核，不链接产品程序。

门类取 A 至 S，大类保留两位字符串。比照 [证监会公告〔2012〕31 号](https://www.csrc.gov.cn/csrc/c101864/c1024632/content.shtml) 与 [公报 PDF 第 68 至 74 页](https://www.csrc.gov.cn/csrc/c100024/c1492226/1492226/files/5f2288e304bf41bc9238c19bcfbdd0af.pdf#page=68) 的数字范围逐行检查。公报嵌入字体的文本顺序不可靠，按渲染页确认边界。原季表中四个门类名称被截断，涉及五行。仅这些行使用大类编号查指引，标为 division_rule，其他行标为 printed。page 与 row 为 PDF 从 1 起算的页码和去表头数据行。rule_page 为指引公布门类区间的 PDF 页码。

## 可识别范围

两季共有 3,866 码，门类变化 8 码，大类变化 11 码，仅二季度有 12 码，仅三季度有 159 码。不得以较晚的表反补较早的缺失。仅对境内上市公司原始六位代码精确匹配，保留 B 股，不对同号基金及境外证券推断身份。

指数成分和权重必须另有同一估值日的独立证据，先将指数成分股和季报重仓股都用同一张字典映射，再比较同分母下的行业暴露。中证行业指数名称、季度行业总表和单股门类之间没有普遍的一一对应关系。对缺少某侧证券或权重的部分应报告覆盖和未知质量，不能以零替代，不能据此推算全组合持仓。

## 国证创业板指的两份独立月报

在同一研究数据根下，以 `industry/official-weights` 存放独立的原文和签收凭据，以 `industry/cni-v1` 存放只读核查结果。本地使用 [openpyxl 3.1.5](https://pypi.org/project/openpyxl/3.1.5/) 的只读模式和标准库 OOXML 字段解析两种方法交叉核对。openpyxl 为 MIT 许可，仅本地使用。工作簿不执行公式、不更新外部链接、不写回。

复核已有的独立资料，按[校验记录](../REPLAY.md)设置输入摘要。原始下载文件应含相应 URL、大小、实际获取时刻及 SHA256 的本地回执。为两份月报保留价指数原生分类和已揭示部分，禁止从前十个成分恢复其余权重，也不能把月报原生分类直接当作证监会门类。先用 `python3 -B verify_cni_monthly.py "$DATA"` 验证已存资料，另用 `python3 -B test_cni_monthly.py "$DATA"` 执行异常输入检查。

## 2019 年四季度的条件核验

[上交所《2020 年市场资料》](https://www.sse.com.cn/aboutus/publication/factbook/documents/c/10170562/files/da4f403a0b7443fa9b2ba2e002d38f10.pdf#page=59)第 51–52 印刷页对应 PDF 第 59–60 页，主表含流通股数、流通市值、收盘价与指数权重。公开索引可读到连续文字，原始链接的直接下载曾返回 404，未取得完整 PDF 字节。相邻的 180 指数表用于同册交叉核对。年鉴回顾 2019 年，表题未载具体权重时点。以 2019-12-31 收盘作为条件场景，只作事后敏感性分析。不能从当天同价推断指数权重的实际首见时刻。

[证监会 2019 年第四季度分类](https://www.csrc.gov.cn/csrc/c100103/c1451996/content.shtml)公告日期为 2020-01-10。[官方附件](https://www.csrc.gov.cn/csrc/c100103/c1451996/1451996/files/1616066676808_31329.pdf)第 88 页一处标题截断，按官方大类编号 80 识别为 O，并保留证据类型。输入目录 `$DATA/industry/2019-raw` 需要 `2019Q4.pdf` 及 `2019Q4.pdf.receipt.json`。回执含 url、status、sha256、publication_date 和带时差的 start、received_at、validated_bytes_at。另需前述 2012 公报。

独立审核后的数字转录只供许可范围内的本地检查，不随源码提供。两张 UTF-8 CSV 使用 LF 和原表顺序，行号从每页去表头后的第一行开始。首张 `sse50-indexed.csv` 的列为 `pdf_page,row,symbol,name,shares_10k,market_value_10k_cny,close_cny,weight_pct`。第二张 `sse50-peer.csv` 取同册 180 表中相同证券，列为 `pdf_page,row,symbol,shares_10k,market_value_10k_cny,close_cny`。百分比保留原始两位小数，证券码为六位文本。

```sh
python3 -B dictionary.py "$DATA/industry" "$NEW/industry19"
python3 -B weights.py "$DATA/industry" "$NEW/industry19"
python3 -B audit.py "$DATA/industry" "$NEW/industry19"
```

假设表中百分数按最接近 0.01 个百分点舍入，保守纳入两个端点。行业的边际区间同时与全组合权重和为 100% 的条件相交。各行业不一定能同时取各自极值。印刷权重、理论约束和可行例分别保留，计算不借用持仓训练或替换缺失成分。
