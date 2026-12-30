# 视觉质检 · RK3576 C++ 六角螺母检测工位

把一颗六角螺母平放在镜头下，让中心孔对准屏幕上的青色十字。等手移开、画面稳定后，用纸片挡住蓝色光电开关。工位会锁定原图，检查六条外边、内孔和端面。当程序把贯通缺口判为 NG，并确认螺母仍在原位时，红灯亮起，蜂鸣器报警。按下金属按钮可以消音，随后还能在「历史与复核」里调出当时的原图。

工程名为 **IndustrialVision**，使用 **C++17、Qt、OpenCV 和 SQLite**，在 **飞凌 OK3576-C** 上运行。读源码可以先看[检测算法](#algorithm)，再从[源码入口](#source)跟踪一次接件。已有台架可以直接看[怎样检测第一颗螺母](#inspect)。只有电脑也能[编译离线工具](#build)，用仓库里的木桌空台图[跑一次回放](#replay)。

**当前台架使用 PIXEL-2 像素规则，结果仅供试运行和人工复核，禁止据此自动放行。** 小规格和大规格按图像中的像素范围区分。界面显示的孔径单位是 `px`。

## ✨ 项目特性

- **两种规格共用一个工位**　把大小两种螺母分别放到同一个十字上。程序根据外轮廓面积、对边距离和孔径选择对应的规则包，保留本次匹配的规格和定位依据。
- **随工件调整曝光**　放件时出现短暂手影，可以先移开手，等亮度恢复。程序会观察螺母端面的反光和孔边细节，调整相机曝光，并在稳定后重新判断。
- **区分缺口与反光**　对外沿通向内孔的暗带，结合剩余外边和后续画面核对缺口。规则还会检查边缘破损、疑似划痕和磕碰。成像或定位证据不足时，可转入人工复核。
- **报警需要确认**　蓝色光电开关负责工件到位，金属按钮负责确认报警。NG 锁定后，即使先抽走纸片，报警仍保留，方便操作员找到刚才的异常件。
- **更换检测底板**　可以分别学习木桌、黑色哑光板和灰色哑光板的空台画面。换回原来的工位时，可以在参数页切回已保存的背景。
- **按件回查**　从最近一次判定打开检测记录，对照锁定原图、缺陷叠图和判定依据。复核结论与机器原判分别保存，还可以按时间和配方导出记录。

## 支持的运行方式

| 想做什么 | 使用入口 | 运行前要准备什么 |
| --- | --- | --- |
| 在电脑上先跑通一张图 | [单帧回放](#replay) · `iv_replay --single` | 仓库自带空台图和两套规则包，PC 端即可完成 |
| 在开发板上采集样本 | 普通版 `iv_station` · [采集配方](config/capture-suyin.json) | 接入 USB 摄像头和显示器，试拍或连拍空台与实物 |
| 看实物检测和声光联动 | [像素台架](#station) · `iv-pixel.service` | 准备摄像头、CAN 模块、光照探头、塔灯、开关和对应配方 |
| 对照一批样本或追查误判 | [离线分析](#analysis) · `iv_eval`、`iv_reinspect` | 批量检测使用主图清单，历史重算使用工位数据和当时的程序包 |
| 从另一台电脑看工位状态 | [Modbus TCP](#modbus) · 只读 | 工位与上位机网络互通，配方中的两个地址与现场一致 |

**只有预览，没有检测结果时**，先看加载的配方。仓库根目录的 [config/station.json](config/station.json) 默认用于采集。台架安装目录里的同名文件由 [bench/prepare.py](bench/prepare.py) 根据 [PIXEL-2 参考配方](bench/station.reference.json) 生成，两者用途不同。

## 📐 项目架构图

```text
┌───────────────────────────┬───────────────────────────┬───────────────────────────┐
│        USB 摄像头         │      CAN 继电器模块       │      RS485 光照探头       │
│     1280 × 720 · MJPG     │     X1 到位 / X2 确认     │     ttyS5 · 原始读数      │
└───────────────────────────┴───────────────────────────┴───────────────────────────┘
           ↓ 图像                   ↓ 输入和回读                 ↓ 采样状态
┌───────────────────────────────────────────────────────────────────────────────────┐
│              iv_station  ·  飞凌 OK3576-C  /  Linux ARM64  /  C++17               │
├───────────────────────────────────────────────────────────────────────────────────┤
│       相机采集与曝光  →  空台与工件定位  →  连续帧稳定检查  →  锁定本件原图       │
│      Source                Vision                 Cycle              Station      │
│                                         ↓                                         │
│        Engine 调用规则检测  →  Store 保存原图和原判  →  新帧确认工件仍在位        │
├───────────────────────────┬───────────────────────────┬───────────────────────────┤
│      Qt 界面 · HDMI       │       现场声光输出        │     Modbus TCP · 只读     │
│    实时预览 / 历史复核    │   Y1 绿 / Y2 红 / Y3 黄   │     FC04 · 输入寄存器     │
│    参数配置 / 质量统计    │     Y4 蜂鸣 / X2 消音     │   最近提交 / 当前有效位   │
└───────────────────────────┴───────────────────────────┴───────────────────────────┘

PC 离线工具   图片或录像  →  iv_replay / iv_eval  →  原图、判定记录和分析结果
                           复用 iv_core，离线运行不驱动继电器
```

[相机入口](src/camera/source.cpp) · [接件流程](src/inspection/cycle/cycle.cpp) · [检测引擎](src/inspection/engine/engine.cpp) · [结果提交](src/inspection/runtime/control/inspect.cpp) · [报警确认](src/inspection/runtime/control/alarm.cpp)

<a id="algorithm"></a>

## 🔍 检测算法 · 从相机原图到 OK、NG 和 REVIEW

从 [Vision::observeOne](src/vision/vision.cpp) 开始看。它把一帧画面拆成下面八步，某一步无法继续时，就把这一步的原因和已经测到的数值留在 `Observation` 里。想知道画面为什么一直停在「待检测」，先看这里。想知道已经入库的一件为什么判为 NG，再看 [Engine::inspect](src/inspection/engine/engine.cpp)。

```text
checkExposure → checkPresence → segment → checkExterior
                                              ↓
    align     ← checkQuality  ← locatePose ← locateBore
      ↓
      ├── 内孔闭合 ──→ 端面划痕 / 磕碰 / 孔边与外沿缺料 ──→ 分通道比较阈值
      └── 大规格开口 → 核对暗通道、剩余金属环和内外连通性 → NG 或 REVIEW
```

### 从木桌上找到螺母

**空台和手影。** [frame.cpp](src/vision/detection/frame.cpp) 计算检测区域的平均灰度、帧间变化和相对空台的前景占比。参考配方里，前景占比不超过 1.5% 时还要检查最大的局部变化区域，超过 255 px² 就不能确认空台。占比达到 2.5% 才进入有件分支。学过的底板还会先估算整块背景的亮度偏移，避免把桌面整体变亮当作放件。

**端面反光。** 桌面和螺母共用一个画面，青框平均灰度正常时，金属端面仍可能白成一片。[FaceExposure](src/camera/exposure/face_exposure.cpp) 在孔周围的环形区域测光，调整曝光期间的帧不计入稳定帧。[quality.cpp](src/vision/detection/quality.cpp) 还会检查饱和区域、阴影和拉普拉斯方差。大规格光滑端面纹理少时，程序会结合可见金属占比、孔边梯度和六角边缘的拟合误差复核清晰度。

**找外边和孔。** [segmentation.cpp](src/vision/detection/segmentation.cpp) 对亮金属分割，做 3 × 3 闭运算，再从轮廓层级中找外沿和内孔。端面偏暗、原阈值只留下部分轮廓时，程序可尝试 Otsu 自动阈值。仅靠这次补救找到的轮廓会留下 `low_contrast_outline`，不能直接判为 OK。

<a id="specs"></a>

### 怎样识别大小两种规格和不同摆放角度

[参考配方](bench/station.reference.json) 中的 `roi_xywh` 为 `[340, 370, 196, 196]`。在 1280 × 720 的原图上，青框左上角位于 `(340, 370)`，宽高均为 196 像素。程序先在青框中测量，遇到面积偏大或轮廓被青框截断的候选件，再按大规格向四周各扩 32 像素，从原图重新分割。

| 规格 | 外轮廓面积（px²） | 对边距（px） | 孔径（px） | 对应规则 |
| --- | --- | --- | --- | --- |
| 小规格 | 3570～6630 | 65～91 | 37～57 | [pixel](bench/models/pixel/rules.json) |
| 大规格 | 11500～16100 | 112～144 | 66～86 | [pixel-large](bench/models/pixel-large/rules.json) |

六角螺母每转 60°，外形就重复一次。[geometry.cpp](src/vision/detection/geometry.cpp) 利用这个周期估算朝向，把原始轮廓点分到六条边，取每条边投影的中位数。至少找到两组方向独立的对边，才能用各组中线求出中心，再检查孔心偏移和边缘拟合误差。

比如外轮廓面积约 13800 px²、对边约 128 px、孔径约 75 px 的样件会落入大规格范围。[alignment.cpp](src/vision/detection/alignment.cpp) 按测得的中心、角度和该规格的固定比例，把原图和掩膜对齐到 512 × 512 画布。保留正反变换矩阵 `A`、`Ai`，便于把画布上的缺陷位置标回原图。此时只确定了工件位置和规格，下一步才检查缺陷。

### 孔边反光、外沿缺料和贯通缺口怎样区分

内孔闭合时，[Rules::infer](src/vision/rules/rules.cpp) 在对齐图上分别给三类缺陷打分。任一通道的分数**严格大于**它自己的阈值，就会把通道名写进 `rules.triggered` 并判 NG。热图中的颜色用于显示，实际判定读取各通道的原始分数。

| 检查项 | 怎样找到疑似缺陷 | 怎样计算分数 |
| --- | --- | --- |
| 划痕 `scratch` | 端面先做高斯平滑，再用 7 × 7 白顶帽和黑帽提取局部亮纹、暗纹，筛选细长连通区域 | 平均超出像素阈值的灰度 × 跨度，取最高分 |
| 磕碰 `dent` | 用 21 × 21 的核提取较大斑块，按面积和长宽比筛选 | 平均超出像素阈值的灰度 × 区域面积，取最高分 |
| 缺料 `chip` | [rules_edges.cpp](src/vision/rules/rules_edges.cpp) 每隔 0.5° 测一次内外半径，检查孔边向外扩或外沿向内缩的连续区段 | 至少连续 3 条射线超差，按深度和弧长累计，取最明显的一段 |

**完整螺母也可能有一圈暗边。** 对大规格件上符合条件的单段临界缺料，`bevelCheck` 会再次测量边缘，检查倒角造成的明暗变化。若复测后得到 OK，实机上的 `Engine::confirmRim` 还会核对锁帧前的两帧。位置、角度或缺陷证据对不上时，转为 REVIEW。因此单张照片回放和现场三帧复核可能得到不同结论。

**缺口从孔边一直通到外沿时，轮廓会变成 C 形。** 大规格分支在找不到正常闭孔时调用 [throughNotch](src/vision/detection/notch.cpp)，每隔 1° 向外采样一次，寻找单个连续 4°～45° 的开口。再核对开口方向的暗通道、剩余金属环和拟合孔径。[inspectThroughNotch](src/inspection/engine/engine.cpp) 从对齐掩膜中心做漫水填充，确认内孔连到外界且锁帧证据一致，才给出 NG 并在原图上标出 `C1`。进入该分支后，证据有冲突就交给人工复核。

### 为什么实机需要连续几帧

[Cycle::advance](src/inspection/cycle/cycle.cpp) 依次等待清台、X1 到位和画面稳定。参考配方需要连续 3 帧合格且规格一致。对于贯通缺口，[PartSignature](src/inspection/cycle/cycle.hpp) 还会比较开口方向、宽度和起点。方向差超过 8°、宽度差超过 6 px 或起点移动超过 8 px，稳定帧就要重新累计。

锁帧后，工位按这一帧的规格选规则包。判定过程中如果取走工件，程序可能把本次结论改为 REVIEW，并保留原始视觉判定。排查误报时，先看证据里的 `quality.spec_id` 和 `rules.triggered`。如果触发项包含 `chip`，再看 `rules.chip.method` 是否为 `through_notch`，就能区分贯通缺口和普通边缘缺料。

**样本范围**　随仓库提供的两套 `rules.json` 各登记了 1 张拟合主图和 1 张验证主图。评估误报率和漏检率还需要更多独立实物、不同角度和人工标注，详见[批量评估](#analysis)。

## 📁 项目结构

```text
rk3576/
├── README.md                         # 检测算法、源码导读、编译与台架操作
├── CMakeLists.txt                    # 构建目标、可选后端和安装规则
├── CMakePresets.json                 # host 与 ok3576 两套构建预设
├── cmake/                            # ARM64 交叉工具链、依赖查找和数据库模板
├── src/
│   ├── app/                          # Qt 程序入口、已安装版本检查和预检
│   ├── camera/                       # 相机与图像来源
│   │   ├── capture/                  # V4L2 设备识别、取帧和相机控制
│   │   ├── calibration/              # 相机畸变校正映射
│   │   ├── exposure/                 # 端面测光、自适应曝光和光照分析
│   │   ├── preview/                  # 校正预览和青框灰度
│   │   ├── replay/                   # 录像、图片序列与帧时间戳
│   │   └── samples/                  # 样本登记、清单校验和导出
│   ├── vision/                       # 空台背景、螺母定位与缺陷规则
│   │   ├── vision.cpp                # 单帧分析顺序和双规格匹配
│   │   ├── recipe.cpp                # 将规格配置与规则包绑定
│   │   ├── background/               # 空台学习、保存和切换
│   │   ├── detection/                # 分割、几何定位、缺口识别和图像对齐
│   │   └── rules/                    # 边缘与端面评分、规则包读写
│   ├── inference/                    # 可选特征提取、特征库构建和检索
│   ├── inspection/                   # 检测工位
│   │   ├── station.hpp               # 界面可调用的工位接口
│   │   ├── cycle/                    # 清台、放件、稳定、锁帧和操作提示
│   │   ├── engine/                   # 选择检测方式，汇总判定与图像证据
│   │   └── runtime/                  # 组织一次完整的检测及结果查询
│   │       ├── capture/              # 图像交接、测光、样本采集与回放
│   │       ├── control/              # 触发、提交、报警确认与清台
│   │       ├── diagnostics/          # 设备健康、运行指标与耗时记录
│   │       └── recovery/             # 恢复设备、重载配方与切换后端
│   ├── devices/                      # CAN、RS485 光照与 Modbus TCP 网关
│   ├── storage/                      # SQLite 记录、日志、归档和 CSV 导出
│   ├── ui/                           # Qt 界面
│   │   ├── pages/                    # 实时检测、参数配置、历史、统计和监控
│   │   ├── panels/                   # 背景管理、设备状态和系统信息
│   │   ├── dialogs/                  # 检测区、采样和光照设置弹窗
│   │   ├── history/                  # 检测证据和发布记录的展示
│   │   └── widgets/                  # 图片、图表、筛选控件和主题
│   ├── release/                      # 发布包与版本管理
│   └── common/                       # 公共类型、配置校验和声光信号定义
├── bench/
│   ├── station.reference.json        # PIXEL-2 台架参考配方
│   ├── desk.png                      # 原木桌空台基准图
│   ├── models/                       # pixel 小规格、pixel-large 大规格
│   ├── prepare.py                    # 核验规则包和空台图，生成运行配方
│   ├── install.sh                    # 在开发板上首次安装台架
│   ├── mode.sh                       # 切换采集界面和台架界面
│   ├── iv-pixel.service              # 台架的 systemd 服务
│   └── Read-Station.cs               # Windows 只读上位机示例
├── config/                           # 通用采集配方、相机和光照协议配置
├── db/                               # 工位数据库建表和升级脚本
├── deploy/                           # 采集、普通工位与回放服务
└── tools/                            # 命令行工具
    ├── calibration/                  # 相机标定和工位环境准备
    ├── analysis/                     # 成像分析、图像回放与历史重算
    ├── evaluation/                   # 批量评估、覆盖统计和配准对照
    └── common/                       # 工具共用的输出格式
```

<a id="source"></a>

### 从哪个源文件开始读

先看 [CMakeLists.txt](CMakeLists.txt) 中的目标依赖。`iv_core` 包含采集、定位、规则和接件周期，PC 的离线工具也链接它。`iv_storage` 负责持久化，`iv_devices` 负责现场设备，`iv_distribution` 管理发布包。`iv_station` 在板端把这些库与 Qt 界面组合起来。

| 想跟踪哪一步 | 从这里进入 | 重点看什么 |
| --- | --- | --- |
| 开机到看到预览 | [main.cpp](src/app/main.cpp) → [station.cpp](src/inspection/station.cpp) → [camera.cpp](src/inspection/runtime/capture/camera.cpp) | 打开配方、恢复运行记录、启动设备和相机。`CameraFeed` 把最新帧交给控制线程，界面保留独立的预览引用 |
| 一帧变成一次检测 | [control/cycle.cpp](src/inspection/runtime/control/cycle.cpp) → [cycle/cycle.cpp](src/inspection/cycle/cycle.cpp) | `consume` 将图像和采集时的设备快照配对。`Cycle::advance` 根据清台、到位和稳定帧决定继续等待、锁帧或转复核 |
| 检测结果写入数据库 | [inspect.cpp](src/inspection/runtime/control/inspect.cpp) → [engine.cpp](src/inspection/engine/engine.cpp) → [store.cpp](src/storage/store.cpp) | `begin` 固定本件原图、配方和设备状态。`Store::reserve` 建立待完成记录，`Engine::inspect` 判定，`Store::finish` 保存证据并提交结果 |
| 结果如何驱动塔灯 | [alarm.cpp](src/inspection/runtime/control/alarm.cpp) → [devices.cpp](src/devices/devices.cpp) → [can.cpp](src/devices/can/can.cpp) | 提交回执后用新帧核对工件是否仍在位，`desired` 计算目标输出，`runCan` 写入并核对回读 |
| 为什么页面只显示一条记录 | [live_page.cpp](src/ui/pages/live_page.cpp) → [history_page.cpp](src/ui/pages/history_page.cpp) → [history.cpp](src/storage/history.cpp) | 跟踪最近一次编号如何带入筛选框，以及时间、实物号、原判和翻页条件如何参与查询 |

可以对照[公共数据结构](src/common/types.hpp)阅读上面的调用过程。`Frame` 保存原图、相机会话、帧号和时间。`Observation` 保存定位与质量信息，定位成功后带有 `AlignedPart`。`Scores` 保存通道分数与热图，`Result` 汇总判定和图像证据。实时界面通过 [Station](src/inspection/station.hpp) 读取状态，暂停时[预览测光](src/inspection/runtime/capture/exposure.cpp)不会推进接件周期。

例如，要调整大规格螺母对反光的处理，先从 [quality.cpp](src/vision/detection/quality.cpp) 看这一帧能否参与判定，再看 [rules_edges.cpp](src/vision/rules/rules_edges.cpp) 是否把倒角当作缺料。如果只想改「孔边未辨清，请检查反光或缺口」这样的操作提示，从 [guidance.cpp](src/inspection/cycle/guidance.cpp) 和[实时检测页](src/ui/pages/live_page.cpp) 查找对应文案。

<details>
<summary>标准工位的特征库和融合检测在哪些文件里？</summary>

标准工位可按配方选择 `rules`、`bank` 或 `fusion`。[features](src/inference/features/) 负责提取特征，[bank/build.cpp](src/inference/bank/build.cpp) 构建参考库，[bank/scoring.cpp](src/inference/bank/scoring.cpp) 计算最近邻距离。融合模式下，两条分支都有有效分数时，任一分支拒绝就判 NG。

当前 `PIXEL-2` 使用两套 OpenCV CPU 规则包，无需加载 ONNX 或 RKNN 网络。（不同尺寸螺母检测）

</details>

## 🔧 推荐开发环境

在 Linux 或 WSL 的 Bash 终端中打开包含 [CMakeLists.txt](CMakeLists.txt) 的项目根目录。只做离线分析时，准备好下表前两行即可。

| 用途 | 所需环境 |
| --- | --- |
| 通用构建 | C++17 编译器、CMake **3.22** 及以上、Ninja、nlohmann/json 头文件 |
| PC 离线工具 | Qt 6 Core、OpenCV 4 的 core、imgproc、imgcodecs、videoio 和 calib3d、SQLite 3 开发文件、Python 3 |
| ARM64 交叉编译 | `aarch64-linux-gnu-g++-12`、目标端 Qt 5 Core / Gui / Widgets、OpenCV 4.9.0、libmodbus 及 SQLite 头文件 |
| 开发板运行 | 飞凌 OK3576-C、Linux、systemd、Weston / Wayland、Qt 5 平台插件和对应运行库、HDMI 显示器和鼠标 |
| 特征库或融合检测 | 按所选后端另备 ONNX Runtime 或 RKNN SDK、网络和特征库。仓库自带的像素规则使用 OpenCV CPU |

PC 上使用 Debian 或 Ubuntu 时，可先按本机发行版安装开发包。

```bash
sudo apt-get install build-essential cmake ninja-build nlohmann-json3-dev qt6-base-dev libopencv-dev libsqlite3-dev python3
```

下载源码时保留 [bench/models](bench/models/) 和 [bench/desk.png](bench/desk.png)。程序会检查它们的文件摘要。`.sdk/ok3576/` 是本机交叉编译依赖，`build/` 存放编译结果，两者均由 [.gitignore](.gitignore) 排除。

<a id="build"></a>

## 🔨 编译

**PC 离线工具**　在项目根目录执行以下命令。打开 `IV_ENABLE_PIXEL_BENCH` 后，工具才能读取仓库自带的像素配方。

```bash
cmake --preset host -DIV_ENABLE_PIXEL_BENCH=ON -DCMAKE_BUILD_TYPE=Release
cmake --build --preset host --target iv_replay --parallel 4
```

编译成功后可以找到 `build/host/iv_replay`。只想验证图像处理流程，可以直接跳到[第 1 步](#replay)。需要全部六个工具时，再执行 `cmake --build --preset host --parallel 5`。

<details>
<summary>为飞凌 OK3576-C 编译台架程序和普通采集程序</summary>

[交叉工具链](cmake/ok3576-toolchain.cmake) 默认查找 `.sdk/ok3576/`。其中 `qt5/usr/` 放目标端 Qt，`opencv/` 放 OpenCV，`deps/usr/` 放 libmodbus 等依赖。具体文件名见 [ARM64 依赖配置](cmake/ok3576-libraries.cmake)。SDK 放在其他位置时，给配置命令追加 `-DIV_OK3576_SDK=/实际的SDK路径`。

```bash
cmake --preset ok3576 -DIV_ENABLE_PIXEL_BENCH=ON
cmake --build --preset ok3576 --target iv_station --parallel 6
file build/ok3576/iv_station
```

输出应包含 `ARM aarch64`。这个版本只接受独立实机台架配方。PC 的 `iv_replay` 可以离线读取像素配方，台架版 `iv_station` 禁用回放。

要编译普通采集或标准工位版本，另用一个构建目录，避免复用台架开关。

```bash
cmake --preset ok3576 -B build/standard -DIV_ENABLE_PIXEL_BENCH=OFF -DCMAKE_INSTALL_PREFIX="$PWD/build/standard/stage"
cmake --build build/standard --target iv_station --parallel 6
```

普通版程序位于 `build/standard/iv_station`，可搭配 [config/station.json](config/station.json) 采集。两个版本都在开发板上运行，编译命令只在本机生成程序。

</details>

## 🚀 完整运行与使用方法

第一次拿到源码，可以先按第 1 步在电脑上跑通回放。已有台架的操作员从第 3 步开始，先用一颗已知良品熟悉上件和取件，再用一颗有贯通缺口的样件练习消音和复核。两轮都完成后，可以在历史页对照两次锁定的原图。

<a id="replay"></a>

### 1. 在电脑上用木桌空台图跑一次回放

在刚才编译 `iv_replay` 的 Bash 窗口里执行。下面的命令在 `build/` 里新建一个工作目录，保留原来的配方和图片。记下最后打印的目录，后面的[批量评估示例](#analysis)也会用到它。

```bash
demo=$(mktemp -d "$PWD/build/replay.XXXXXX")
(
  set -e
  test -n "$demo"
  cp -R bench/prepare.py bench/station.reference.json bench/desk.png bench/models "$demo/"
  cd "$demo"
  python3 prepare.py
  ../host/iv_replay --config config/station.json --input images --single --out result
  cat result/1/record.json
)
echo "$demo"
```

打开 `$demo/result/1/record.json`，可以看到 `"decision": "REVIEW"` 和 `"reason": "empty"`。输入的 [desk.png](bench/desk.png) 是空木桌，画面里没有螺母。使用 `--single` 后，程序会对这张图单独给出结论。这个结果说明配方、规则包和图像读取流程已跑通，不能用它估算缺陷识别准确率。

| 输出文件 | 可以看到什么 |
| --- | --- |
| `result/recipe.json` | 本次回放使用的配方 |
| `result/1/raw.png` | 送入检测引擎的第一张原图 |
| `result/1/record.json` | 判定、原因和图像质量数据，包括青框灰度与前景占比 |

用自己的图片时，把同一机位拍摄的 1280 × 720 原图放进单独的目录，将 `--input images` 改为该目录的绝对路径，`--out` 换成新目录。只有单张工件照时保留 `--single`。要观察连续接件过程，去掉这个参数，按空台、放件、稳定、取走的顺序提供连续画面。详见[回放入口](tools/analysis/replay.cpp)。

<a id="station"></a>

### 2. 在飞凌板上启动像素台架

已安装台架的开发板启动后，HDMI 上会出现「视觉质检」。如果没有看到窗口，在**开发板终端**里查看服务状态和最后 50 行日志。

```bash
systemctl status iv-pixel.service --no-pager
journalctl -u iv-pixel.service -n 50 --no-pager
```

下表对应 [PIXEL-2 参考配方](bench/station.reference.json) 和[输入输出定义](src/common/signals.hpp)。蓝色槽和圆形按钮分别接到两个输入，塔灯和蜂鸣器使用四路输出。

| 硬件 | 接口或信号 | 在这一轮检测里做什么 |
| --- | --- | --- |
| 飞凌 OK3576-C 开发板 | HDMI、USB | 运行 `iv_station`，通过显示器和鼠标操作五个页面 |
| USB 摄像头和俯拍支架 | Suyin HD，1280 × 720，MJPG | 固定在桌面上方，拍摄空台、螺母端面和中央通孔 |
| CAN 继电器模块 | `can0`，250000 bit/s，节点 1 | 读取开关，切换灯和蜂鸣器，回读输出状态。X3、X4 留空 |
| 蓝色 U 形光电开关 | X1 | 纸片挡住光路，通知工位这颗螺母已放稳 |
| 圆形金属按钮 | X2 | NG 报警后按一次，确认并消音 |
| 三色塔灯和蜂鸣器 | Y1 绿、Y2 红、Y3 黄、Y4 蜂鸣 | 指示接件、判定和报警状态。实体绿灯取决于该工位的许可配置 |
| 白色半球光照探头 | RS485，`/dev/ttyS5`，站号 1 | 记录工位光照变化。参考配方显示原始值，未换算为勒克斯 |

<details>
<summary>第一次安装到已准备好运行环境的飞凌板</summary>

先按[编译](#build)一节生成 ARM64 台架版。在**电脑的项目根目录**执行下面的命令，把程序、规则包和安装脚本放进一个全新的目录。核对输出中每个文件均通过校验。

```bash
pkg=$(mktemp -d "$PWD/build/pixel.XXXXXX")
(
  set -e
  test -n "$pkg"
  cp -R bench/models bench/desk.png bench/station.reference.json bench/prepare.py "$pkg/"
  cp bench/install.sh bench/mode.sh bench/iv-pixel.service "$pkg/"
  install -Dm755 build/ok3576/iv_station "$pkg/bin/iv_station"
  cd "$pkg"
  sha256sum bin/iv_station install.sh mode.sh iv-pixel.service prepare.py station.reference.json desk.png models/*/* > sums
  sha256sum -c sums
)
echo "$pkg"
```

把打印出的目录整体复制到开发板上的一个新目录。不要复用第 1 步的回放目录，安装脚本会自己生成 `config/station.json` 和 `images/desk.png`。

[服务文件](bench/iv-pixel.service) 使用 `forlinx` 用户和组、`video` 和 `dialout` 附加组，以及 Weston 的 `/run/wayland-0`。板上需备好 Python 3、`sha256sum`、`ip`、Qt Wayland 插件和程序所需的动态库。检查 `/home/forlinx/IndustrialVision/` 已存在，原采集服务 `iv-capture-ui.service` 可用，网络地址与[网关配置](#modbus)一致。安装会切换前台程序，先结束采集、暂停接件并清空工位。

在**开发板上刚复制的目录**内执行以下命令。

```bash
sudo bash ./install.sh
systemctl status iv-pixel.service --no-pager
```

[安装脚本](bench/install.sh) 校验文件、生成配方，随后安装并启用台架服务。默认程序目录是 `/home/forlinx/IndustrialVision/pixel-1/`，里面的配方版本为 `PIXEL-2`。如果程序目录或 `/etc/systemd/system/iv-pixel.service` 已存在，脚本会拒绝覆盖。保留原来的工位数据和现场配置，已安装的板子无需重复执行首次安装。

两套服务都安装好后，可以在清台并暂停后用 [mode.sh](bench/mode.sh) 切换。`sudo /home/forlinx/IndustrialVision/pixel-1/mode.sh pixel` 打开检测台架，末尾改成 `capture` 打开采集界面。切换会同时改变下次开机启动的服务。

</details>

### 3. 固定摄像头，确认空台和背景

进入 **实时检测**，让镜头垂直朝下，青框和外侧虚线内只留平整的桌面。把接线、蓝色开关和支架移出检测区。右上角写着「开始接件」时，工位正在暂停预览。写着「暂停接件」时，工位已经开始接件。

打开 **设备监控**，确认相机画面在更新，CAN 输入显示 X1 空闲、X2 松开，光照探头持续返回数据，暂停时输出回读为全关。相机已识别但打不开时，核对设备名和 USB 口。参考配方绑定了 `usb-Suyin_HD_Camera_200910120001-video-index0`，设备身份以 `auto-1.2` 结尾。

换过桌面、底板或机位时，先在暂停状态下打开 **参数配置 → 背景管理**。

1. 在「目标底板」中选择对应的木桌、黑色哑光板或灰色哑光板。
2. 确认外侧虚线内没有螺母和手影，点击 **一键学习背景**。保持画面静止，等程序采完 [15 帧空台图](src/vision/background/desk_sample.hpp)。
3. 看到目标底板标为「使用中」后，回到实时检测。换回学过的底板时点「切换底板」，使用随包提供的木桌图时点「恢复原木桌」。

重新学习会替换所选底板的背景。若改变了相机高度，螺母在画面里的大小也会变，还要核对[规格范围](#specs)。

<a id="inspect"></a>

### 4. 检测第一颗螺母

1. **清台**　先拿走螺母，抽出蓝色槽里的纸片，松开金属按钮。点击右上角 **开始接件**，等黄灯亮起。参考配方连续确认 5 帧空台后，屏幕显示「可放件」。
2. **放件**　把一颗已知良品平放在木桌上，孔朝镜头，孔中心对准青色十字，六条外边都留在框内。要跟踪同一颗实物的多次检测，可以在触发前填写「实物号」。
3. **等画面稳定**　手移开，X1 继续留空。放件时手影使画面短暂变暗，先保持螺母不动，等亮度恢复。
4. **触发检测**　看到「放稳后用纸片挡住 X1」后，将不透明纸片插入蓝色 U 形槽，维持遮挡直到右侧「本件判定」出现结果。螺母始终留在镜头下，槽里只放纸片。
5. **取件**　如果判为 OK，查看右侧的检测编号和输出回读。取走螺母、抽出纸片，等「可放件」再放下一颗。其他结果按下表处理。

**OK 时绿灯亮多久？** 页面顶部显示「绿灯试用 · 2 秒」时，本件确认有效且 X1 保持到位，Y1 最多亮 2 秒。提前抽走纸片可能让绿灯提前熄灭。仓库参考配方默认未启用实体绿灯，换到新板后要以该板的状态提示为准。许可校验见[绿灯配置](src/common/green_permit.cpp)，实际输出见[设备控制](src/devices/devices.cpp)。

### 5. 用缺口件走一遍报警、消音和清台

选一颗已经确认有缺口的大规格样件，缺口从六角外沿一直通到内孔。等「可放件」后，按上一步放到十字上。看到「疑似缺口，放稳后用纸片挡住 X1 至判定」时再挡住光路。屏幕上出现「疑似」时，程序还在预览，最终结论看右侧的 **本件判定**。

| 本件判定 | 台架表现 | 接下来怎么做 |
| --- | --- | --- |
| OK | 已启用的检查项通过，绿灯按本机许可指示 | 取件、抽出纸片，等下一轮。试运行结果仅供参考 |
| NG | 红灯亮，蜂鸣器响，界面锁定本件 | 按一下 X2 或点击「消音」，隔离本件，再清台 |
| REVIEW | 需要人工复核，台架通常保持黄灯 | 单独留件，打开记录查看成像、定位或判定原因 |
| ERROR | 本次检测出错 | 保留检测编号，查看事件和设备状态，按故障提示处理 |

**先抽出纸片，为什么红灯还亮？** X1 只报告工件是否到位。NG 锁定后，先松开 X1 或先拿走螺母，都保留这次报警。等报警出现后按下并松开 X2，蜂鸣停止。螺母还在或 X1 仍被挡住时，红灯继续亮。确认并清台后才能开始下一件。若已经暂停，仍提示上件 NG 尚未确认，先隔离该件，再按 X2 或点「确认 NG」。

### 6. 查找检测记录，复核并导出结果

点实时页右下角 **查看记录**，会带着最近一次提交的检测编号进入「历史与复核」。这里通常只显示一条。想看刚才两次检测，清空「完整或部分检测编号」和其他不需要的筛选条件，选择「全部原判」，把起止时间设到覆盖这两次操作，再点 **查询**。

选中记录，先看「原图」和「叠图」确认标记落在孔边、外沿还是端面，再对照「判定依据」「锁帧条件」和「事件」。填写复核人、选择结论、填写复核理由后，点击 **提交复核**。程序保留原判，后续可以在「历次复核」里查看人工结论。

- **历史与复核 → 导出 CSV**　导出符合查询条件的检测记录。
- **质量统计 → 更新统计**　按时间和配方查看结果分布。填写过实物号的样件可以用「导出复检」对照多次判定。
- **导出接件周期 / 导出单件耗时**　前者还包含未建单的接件过程，后者区分定位、判定和提交耗时。

台架默认把数据库放在安装目录下的 `data/bench/station.db`。如需离线重算，正常停止工位服务后备份整个 `data/bench/` 及对应版本的程序包，保留原图、规则和当时使用的背景。

### 7. 暂停接件或从故障中恢复

结束一轮后，取走螺母、抽出纸片，确认没有待处理的 NG。点 **暂停接件**，等按钮变成「开始接件」，到「设备监控」核对输出回读。此时可以保留相机预览。

如果相机断流、CAN 超时或程序上次意外退出，先看「设备监控」里哪一项异常。排除原因后按提示点「重试连接」，确认相机、输入、光照和输出回读恢复，工位已清空，再点「确认恢复」。回到实时页，确认没有待处理的工件后重新开始接件。

## 📊 运行结果与常见问题

复查一次检测时，先对照 **本件判定** 和 **最近提交**。前者显示当前工件的状态，后者保留最近写入数据库的结果。工件取走后，右侧可以同时出现「待检测」和上一颗的 OK 或 NG。

| 想确认什么 | 在哪里看 | 正常结果或处理方法 |
| --- | --- | --- |
| 一放螺母就提示清台？ | 实时检测上方的操作提示 | 启动时先让相机看见空台，等「可放件」再放螺母。「等亮度恢复」时先保持原位，明确提示上件中断时再取走重放 |
| 桌面已经空了，仍提示清台？ | 参数配置 → 背景管理 | 检查外侧虚线内有没有线头、支架或蓝色开关。核对使用中的底板，必要时重新学习空台 |
| 青框灰度正常，为什么还提示成像问题？ | 实时页下方的端面过曝、清晰度和孔径 | 青框统计包含桌面。螺母端面仍可能局部发白，孔边也可能模糊。等自动调整结束，再看孔边和六角外沿是否清楚 |
| 提示「对边不清」或「轮廓尺寸异常」？ | 定位图和下方的规格、轮廓面积、孔径 | 让中心孔靠近十字，保持工件平放且外沿完整入框。按[规格表](#specs)核对机位与样件，缺口件还要看[缺口定位](src/vision/detection/notch.cpp) |
| 蓝色开关指示灯变了，工位没反应？ | 设备监控 → CAN 输入 | 看 X1 是否从空闲变为到位。若已到位，确认先等到提示再遮挡，并保持到显示判定 |
| 历史里有结果，现场没亮对应的灯？ | 历史与复核 → 事件，设备监控 → 现场输出 | 看是否出现 `HISTORY_ONLY`。提交后还要用新画面确认工件仍在位。提前取件或松开 X1 可能只留下历史记录。OK 还要核对 Y1 许可 |
| 回放报配方不支持或文件已存在？ | 编译目录和工作目录 | 确认 PC 工具编译时启用了 `IV_ENABLE_PIXEL_BENCH`。`prepare.py` 拒绝覆盖已生成的文件，重新执行第 1 步会创建新目录 |
| 想知道一件为什么等了很久？ | 质量统计 → 导出接件周期、导出单件耗时 | 对照到位、锁帧、判定和写入时间。界面上的「提交耗时」只反映提交阶段 |

## ⚙️ 配置与常用命令

以下命令从项目根目录执行。完成[PC 编译配置](#build)后，运行 `cmake --build --preset host --parallel 5` 即可生成下表六个程序。工具共用工位的图像处理和配方代码。

| 想做什么 | 命令或入口 | 输入和结果 |
| --- | --- | --- |
| 标定摄像头 | [iv_calibrate](tools/calibration/calibrate.cpp) | 用棋盘图估算相机参数，结合尺度参照建立毫米换算，也可以单独校正图片 |
| 为标准工位准备检测环境 | [iv_prepare](tools/calibration/prepare.cpp) | 读取标定结果、空台照和工件照，生成背景与定位参数。像素台架使用上文的 `bench/prepare.py` |
| 对照成像条件 | [iv_light](tools/analysis/light.cpp) | 比较两个区域的灰度、对比度和饱和比例，或按光照试验清单生成报告 |
| 重放一段上件过程 | [iv_replay](tools/analysis/replay.cpp) | 输入图片目录或录像，输出原图和单件判定。加 `--single` 逐帧检查 |
| 追查一条误判 | [iv_reinspect](tools/analysis/reinspect.cpp) | 读取历史原图、锁帧配方和对应版本的程序包，比对原判与单帧重算结果 |
| 对照多颗样件 | [iv_eval](tools/evaluation/eval.cpp) | 读取主图清单，按实物号、样本号输出结果和原因 |

### 比较两个区域的亮度

想看青框和右侧相邻区域的亮度差异，可以直接读取随包空台图。两组参数依次是各自左上角的 `x`、`y`、宽和高。

```bash
build/host/iv_light bench/desk.png 340 370 196 196 536 370 196 196
```

这张空台图两个区域的平均灰度约为 **123.45** 和 **109.60**。换成自己的图片后，可以把两个框分别放在疑似划痕和旁边的正常端面上，两个区域不能重叠。

<a id="analysis"></a>

### 批量回放和历史重算

沿用[第 1 步](#replay)同一 Bash 窗口中的 `$demo`。下面给空台图分配一个示例编号，演示最小的批量清单和 CSV 输出。

```bash
(
  set -e
  cd "$demo"
  printf '%s\n' '[{"part_id":"P001","sample_id":"S001","image":"images/desk.png"}]' > input.json
  ../host/iv_eval --config config/station.json --input input.json --out batch
  cat batch/results.csv
)
```

`batch/results.csv` 中，`S001` 对应 `REVIEW`，原因是 `empty`。正式整理样本时，`part_id` 标识一颗实物，`sample_id` 标识一张主图，`image` 的相对路径从清单所在目录算起。每颗实物选一张主图，换角度拍的同一颗保留原实物号，另做回放对照。计算误报、漏检前，先按实物号核对独立的人工结论。

<details>
<summary>用完整检测编号重算一条历史记录</summary>

在「历史与复核」中选中目标记录并点击「复制编号」。将下面三项替换成备份目录、对应的原版本根目录和完整编号。程序需要能读取 `station.db`、`images/` 和记录引用的 `desks/`，还要具备当时使用的检测后端。

```bash
STORE="$PWD/backup/data/bench"
ORIGINAL_PACKAGE="$PWD/backup/pixel-1"
INSPECTION_ID="替换为完整检测编号"
build/host/iv_reinspect --store "$STORE" --id "$INSPECTION_ID" --package "$ORIGINAL_PACKAGE" --out "$PWD/build/reinspect-001"
```

在新的输出目录里查看 `original/`、`replay/` 和 `comparison.json`。原库保持只读。单帧重算可以比较算法判定，涉及连续稳定、X1 时序或报警的问题还需要查看当时的事件记录。

</details>

<a id="modbus"></a>

### 从上位机读取工位状态（可选）

像素台架提供 [Modbus TCP 只读网关](src/devices/modbus/gateway.cpp)。先在「设备监控」查看网关状态。参考配方中 `tcp.bind` 是开发板的内网地址 `192.168.1.202`，`tcp.allowed_client_ipv4` 是允许连接的电脑地址 `192.168.1.235`，端口 `1502`，站号 `1`。部署到其他网络前，按现场地址核对这两项配置。

<details>
<summary>在 Windows 电脑上编译并运行只读客户端</summary>

在安装了 .NET Framework 4.x 的 Windows 10 或 11 上，用命令提示符 `cmd.exe` 打开 [bench](bench/) 目录，编译 [Read-Station.cs](bench/Read-Station.cs)。`--host` 填开发板地址。

```bat
"%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /codepage:65001 /optimize+ /out:Read-Station.exe Read-Station.cs
Read-Station.exe --host 192.168.1.202 --port 1502 --unit 1 --once
```

去掉 `--once` 可持续读取。客户端使用功能码 `04`，一次读完从 0 开始的 40 个输入寄存器。像素台架协议版本为 3。寄存器 2 保存最近一次提交的结果，寄存器 3 的第 4 位（掩码 `0x10`）表示该结果对当前工件是否有效。取件后即使最近结果仍为 OK，有效位也会清零。网关只提供状态查询，无法通过它触发接件或消音。

</details>

## 🧪 离线评测与自检（evaluation/）

[evaluation/](evaluation/README.md) 是 PIXEL-2 的单帧评测工作区：固定规则包不动，填入人工标注的 1280×720 主图后，一键产出判定矩阵、误报/漏检/REVIEW、通道命中、重复一致率和通道裕度表。

- 评测流程与读数注意：[evaluation/README.md](evaluation/README.md)
- 合成夹具自检报告：[evaluation/reports/fixture-smoke.md](evaluation/reports/fixture-smoke.md)（用规则包模板合成，仅验证流程，不代表真实精度）
- 脚本单测：`cd evaluation && python3 -m unittest discover -s tests -v`
- 构建提示：Ubuntu 22.04 自带 nlohmann/json 3.10.5 会在 `vision.cpp:315` 报 `std::optional<Json>` 二义；本机在 `~/.local/include/nlohmann/json.hpp` 放了 3.11.3，配置时加 `-DIV_JSON_INCLUDE_DIR=$HOME/.local/include`。

## ✅ 自动化测试与 CI

host 构建默认启用 CTest（交叉编译时不注册测试）。在项目根目录执行：

```bash
ctest --test-dir build/host --output-on-failure
```

当前共 4 项测试：

| 测试名 | 覆盖内容 |
| --- | --- |
| `cycle_and_signature` | `PartSignature::matches` 的 360° 环绕与 8° / 6 px / 8 px 边界；`Cycle` 的清台计数、重复时间戳忽略、帧间隔超限重置、稳定帧计数与锁帧、规格不一致超时转 REVIEW、周期号递增 |
| `storage_schema_triggers` | SQLite 终判冻结触发器（判定字段不可改）、复核只允许追加（不可改/删）、未终判检测单不可复核 |
| `evaluation_scripts` | `evaluation/tests` 的 Python 单测（manifest 校验与报告内容） |
| `golden_desk_replay` | 用 `evaluation/selftest/manifest.json` 回放 `desk.png` 空台图，校验结果必须为 `REVIEW` / `empty` 且运行完整结束 |

[.github/workflows/ci.yml](.github/workflows/ci.yml) 在 push 到 `main` 和 PR 时，于 `ubuntu-24.04` 上安装依赖、放置 nlohmann/json 3.11.3 单头，执行 `cmake --preset host` 配置、完整构建并运行 CTest。
