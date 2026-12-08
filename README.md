# 惰性示踪管线交接复核

这是一个离线水力试验回放工具。在已给定体积流量的合成管网中追踪惰性示踪物，无需压力求解。交接人员可以核对出口交付的体积、示踪质量和流量加权化验值，也能沿管存、节点来去流及不在交付窗口的出流查账。样本是人工构造的台架工况。

## 构建与运行

Linux、C++17、CMake 和 Make。ASan 检查使用 Clang。

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
build/tracer-handoff fixtures/handoff.plan --check
build/tracer-handoff fixtures/handoff.plan handoff-output
```

`--check` 只核对计划并显示各阶段时间上限、流向和窗口的期望体积。完整运行要求目标目录不存在且其父目录存在。输出发布在所有 CSV 写完后进行。若进程强制中止留下 `.incomplete` 目录，确认无写入者后可选新输出位置继续，或移开遗留目录。已有结果不会被覆盖。

构建同时生成 `order-handoff`（两订单共用接收支线的分配复核，见下文专节）；`ctest` 含 `plans`、`transport`、`deliveries`、`orders` 四个库测试和 `handoff-cli`、`order-cli` 两个端到端测试。

## 计划文本

记录按空白分隔，支持 `#` 注释。标识符限 48 个 ASCII 字母、数字、下划线或连字符。名称区分大小写。引用使用先声明的标识符。时间为整数微秒，管段流量为有符号 mL/s，终端流量为非负 mL/s；浓度用 mg/L。

| 记录 | 后续字段 |
|---|---|
| `tracer-plan` | 版本 1 |
| `step` | 最大请求时间步 |
| `node` | 节点名 |
| `pipe` | 管名、名义上游、名义下游、单元数、米、升、初浓度 |
| `seed` | 已声明管名、首单元索引、排他末索引、初浓度。可多次声明相邻但不重叠区间 |
| `supply`、`outlet` | 终端名、节点名。终端类型固定 |
| `period` | 阶段名、持续时间 |
| `flow` | 管名、流量。负流量交换管的进出端，零为停流 |
| `terminal` | 终端名、流量。供料终端再给一个浓度 |
| `end` | 阶段结束 |
| `window` | 凭证名、出口名、开始时间、排他结束时间、最低交付升数、最高 mg/L |

在第一个阶段或窗口前完成几何声明。每阶段完整声明各管段和终端的流量，节点体积必须平衡。节点视为零容积、瞬时混合。反转时管段索引继续从名义上游计，驻留浓度也不重排。同一出口的窗口不能重叠，窗口可以跨阶段，多个出口的窗口互相独立。单元数上限为 262,144，最长 7 天，并受 3 亿单元步预算约束。默认正性步长限制和事件切割可使实际步长小于请求值。

## 交付记录

- `receipts.csv` 保存窗口累计体积与示踪物质量。化验值为累计质量除以累计体积，零体积的化验值留空。先判定零交付，再判定体积不足，最后按上限判定浓度，等于上下限允许。
- `inventory.csv` 记录每阶段每管段的起末库存、真实流向、进入及离开质量和残差。
- `terminals.csv` 记录供料和出料的总量。出口另拆分窗口内与窗口外。
- `junctions.csv` 以每个节点为单位复核管段流入流出与外部供取料，两端的库存区别归属于管段。
- `field.csv` 记录最终浓度，距离从管段名义上游量起，以单元中心表示。

对流求解采用有限体积法、限幅重构及二级时间积分。交付和库存用求解实际消耗的同一通量核算。在管段边界使用边界单元值，网络全域精度会受混合、流向跳变和限幅影响。已有测试使用解析指数曲线、平移脉冲参考和混合节点的独立计算，验证网格加密、时间加密、非负有界性和守恒。

## 两订单共用接收支线的分配复核（order-plan）

当一个交付窗口内有两笔订单共用同一条接收支线时，总来料流量由外部水力日程决定，订单不能控制流量。`order-handoff`（`tracer-handoff` 也会按首行自动识别 `order-plan`）在事件切割的时间步上，把到达分流点的每一段来料按实际流向一次性记账到订单或互斥的实际去路，并对两条去路各自做管存与化验核算。分配只依赖这段来料的流量加权化验、订单接收时段、质量上限、剩余额度和竞争优先级；所有结果都由同一份事件源路由账派生，事后不改写报表。

```sh
build/order-handoff fixtures/orders.plan --check
build/order-handoff fixtures/orders.plan order-output --peak-rss
build/tracer-handoff fixtures/orders-grid.plan order-grid-output --peak-rss
```

`order-plan` 同样以 `tracer-plan` 风格的空白分隔记录编写，支持 `#` 注释，标识符规则与时间单位（整数微秒）相同；首行必须是 `order-plan 1`。

| 记录 | 后续字段 |
|---|---|
| `order-plan` | 版本 1 |
| `step` | 最大决策/输运时间步（微秒，可选，默认 100000；CFL 会再缩小） |
| `branch` | 共用接收支线名、单元数、升、初浓度（可选；声明后分流点化验由该管段有限体积输运算出） |
| `route` | 去路名、角色 `receive` 或 `bypass`、单元数、升、初浓度。必须恰好各一条，二者在每个时点互斥 |
| `inflow` | 起、止微秒、有符号? 非负 mL/s、mg/L；段间必须首尾相接且从 0 开始，零流量段表示停流 |
| `order` | 订单名、接收开始、排他结束、质量上限 mg/L、最大接收体积升、优先级整数 |

优先级数值越小越高；同一时点多个合格订单竞争时按优先级严格串行填充，同值按声明顺序稳定裁决。每个时间步在所有订单边界与流入段边界处切割，并受各管段 CFL（0.45 系数）限制。对每段来料依次检查三个共同条件：当前时刻是否在 `[begin,end)` 内、该步流量加权化验是否 `<=` 质量上限（等于允许）、剩余额度是否为正（额度残差按尺度相对容差归零，避免十进制配额的浮点残差产生幻影分录）。合格订单按优先级取 `min(本段体积, 剩余额度)`；若高优先级订单在同一时间步内用满额度，该步剩余体积在同一步内继续交给下一合格订单，仍有余量才进旁路。旁路余量按当时闸门状态标注原因：`no_active_order`（无订单处于接收时段）、`quality_over_limit`（在时段且仍有额度的订单无一通过质量闸，哪怕另有订单额度已满）、`quota_exhausted`（存在质量合格且有额度的订单，但其额度合计不足以接住本段）。每笔订单的额度是跨全部流入段/阶段单调累计的单一额度，段边界或多个窗口都不会重置。额度在步内用尽时记录插值得到的 `quota_exhausted` 切换时刻（微秒，可带小数）。

输出目录同样采用 `.incomplete` 暂存、全部 CSV 写完后原子发布、目标必须不存在的约定，包含：

- `orders.csv`：每笔订单的配置与累计接收体积、示踪质量、流量加权化验、剩余额度、分配条数、状态 `received`/`no_material` 及未获料原因（`outside_window`、`quality_over_cap`、`priority_starved`、`no_inflow`、`ok`）。
- `allocations.csv`：逐时间步、逐目标的实际路由分录（订单行原因恒为 `qualified`，旁路行带原因），含体积、质量、化验和订单累计用量；这是不可变的实际流向账。
- `decisions.csv`：每个有来料体积的时间步、每订单的时间/质量/额度三个闸门布尔值、额度前值、分得量与结局（`received`、`skipped_closed`、`skipped_quality`、`skipped_quota_full`、`starved`）。零流量步没有来料决策，不出现在该表。
- `switches.csv`：配置的开/截止、流入段边界、路由签名变化与额度用尽插值时刻，供切换时点核对。
- `inventory.csv`：共用支线（若声明）与 receive/bypass 两条去路的起末示踪库存、进出质量、残差、路由/出口体积和期末化验；每条线残差必须为零。
- `balance.csv`：订单合格接收与三类旁路的体积/质量及占总来量份额，外加 `incoming_total` 对账行；所有去向之和等于外来总量。
- `field.csv`：各线期末单元浓度。

`fixtures/orders.plan` 是异步截止 + 质量越线 + 优先级 + 额度接续的手算基准（alpha 2.50 L/9.10 mg、beta 1.10 L/9.30 mg、旁路 1.40 L/10.60 mg，总来量 5.00 L/29 mg）；`fixtures/orders-lowquota.plan` 核对低余量在 `[300000,400000)` 步内 0.10 L 用尽后同段 0.20 L 接续第二订单、用尽时刻 333333.333 µs；`fixtures/orders-deadline.plan` 核对错位截止之间的 0.50 L 走旁路；`fixtures/orders-grid.plan` 用 262144 单元共用支线做代表性大网格。`tests/orders.cpp` 以独立数值断言核对这些场景的体积、质量、化验与两条去路期末库存，`tests/order_cli.cmake` 核对 CLI 契约、重复运行逐字节一致和发布保护。

## 资源与检查

```sh
cmake -S . -B build-asan -DCMAKE_CXX_COMPILER=clang++ -DHANDOFF_ASAN=ON
cmake --build build-asan --parallel 4
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 ctest --test-dir build-asan -V
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 cmake \
  -DRELEASE="$PWD/build/tracer-handoff" -DASAN="$PWD/build-asan/tracer-handoff" \
  -DINPUT="$PWD/fixtures/resources.plan" -DOUTPUT="$PWD/resource-output" -P tools/acceptance.cmake
```

最后一项对同一大型夹具跑方向反转和终端边界。普通构建按 Linux 的 VmHWM 测整进程峰值，预算 80 MiB。ASan 版本独立运行边界工况。受容器限制只关闭 LeakSanitizer。

订单分配子系统有同样的一套核对（`orders` 与 `order-cli` 已加入 CTest，普通与 ASan 构建均运行全部 6 个测试）：

```sh
ctest --test-dir build --output-on-failure
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 ctest --test-dir build-asan -V
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 cmake \
  -DRELEASE="$PWD/build/tracer-handoff" -DASAN="$PWD/build-asan/tracer-handoff" \
  -DINPUT="$PWD/fixtures/orders-grid.plan" -DOUTPUT="$PWD/order-grid-output" \
  -P tools/orders_acceptance.cmake
```

订单大网格夹具的共用支线为 262144 单元（总计 262272 单元），普通构建峰值 RSS 同样按 VmHWM 核对 80 MiB 预算（实测约 6 MiB）；ASan 版本运行同一夹具并逐行核对 `switches.csv` 中 100000/250000/400000/522222.222/600000/900000/1500000/1600000 微秒等切换时点与三条线的期末库存。
