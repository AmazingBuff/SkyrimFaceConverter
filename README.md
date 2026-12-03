# Skyrim Face Converter

## 命令行工具

`skyrim-face` 读取 Skyrim SE/AE NIF 或三角化 OBJ，并将脸型写入指定的目标 NIF。以同一头模的顶点对应复制时使用 `copy`，跨拓扑的表面拟合使用 `fit`。给 `fit` 提供 `--neutral` 时，工具在原始中性头上建立对应，再按三角形的重心坐标迁移雕刻位移。

从 OBJ 转换时，模板取自当前安装的游戏或模组。先确定角色的性别、种族和 Face Part，再从对应的 `HDPT` 记录找出模型 NIF 和配套的表情、CharGen、种族 TRI。以该 NIF 的基础网格做拟合，输出沿用其顶点索引、三角面、颈口、材质和蒙皮。角色预设可以作为源造型，标准验收的目标始终是 Head Part 的基础网格。

```powershell
skyrim-face inspect target.nif
skyrim-face extract target.nif target.obj --shape 1
skyrim-face copy sculpt.nif target.nif copied.nif --target-shape 1
skyrim-face fit scan.obj target.nif fitted.nif --target-shape 1 --landmarks pairs.txt --weights weights.txt --lock-boundary --base-tri head.tri
skyrim-face map neutral.nif target.nif pair.sfmap --target-shape 1 --landmarks pairs.txt --weights weights.txt --lock-boundary
skyrim-face fit sculpt.nif target.nif transferred.nif --target-shape 1 --neutral neutral.nif --mapping pair.sfmap
skyrim-face verify target.nif fitted.nif --shape 1 --weights weights.txt --base-tri head.tri --morph-tri headchargen.tri
```

- `inspect` 列出形状的块编号。只有一个形状的 NIF 可以省略选择。多形状文件按实际块编号选择头部，示例中的 `1` 随文件变化。输入或中性 NIF 也可用 `--source-shape` 或 `--neutral-shape` 选择形状。
- `pairs.txt` 每行写 `源顶点索引 目标顶点索引`，至少三对非共线点，均从 `0` 开始。特征点用于整体对齐，也沿目标网格边引导附近的局部对应。鼻唇拟合可分别标记鼻尖、左右鼻翼、鼻底、双侧嘴角及上下唇中点。可在四个唇部配对的行末加 `mouth`，将它们用于开放唇缘的局部拟合，原有两列格式可继续使用。提供 `--neutral` 时，源索引对应中性头。省略特征点时，两边需要已经处于相同的局部坐标、朝向和尺度。`copy` 同样要求源和目标的形状局部坐标一致。
- `weights.txt` 每行写 `目标顶点索引 权重`，范围为 `0` 到 `1`。使用该文件时，未列出的点保持模板位置。重合的接缝顶点使用组内最小权重。部分脸部扫描可借此保护颈口、眼眶、嘴唇及口腔。`--max-distance` 以目标 NIF 的局部单位限制查找距离，默认取目标头包围盒对角线的 12%。
- `fit` 会按距离及表面朝向筛选对应。绝对拟合可用附近特征点的连续位移处理找不到合适扫描表面的区域，随后平滑邻域位移并检查边长及三角面方向。如果权重释放了一处集中的开放边界，且附近有至少四对有效特征点，工具可对唇缘两侧应用同一局部变换。提供 `mouth` 标签时，局部变换仅选用带该标签的点，过渡范围由这些点和鼻部等独立特征点的位置决定。唇缘变形靠近固定顶点时会按网格距离平滑减弱。带 `--neutral` 的相对迁移按实际源面对应抽取源雕刻位移。零权重和锁定边界在两种模式下都保持原位。
- `--lock-boundary` 固定目标几何的开放边界，包括眼口边界。检查时把同一空间位置的接缝顶点视作同一点。需要调整唇缘时，可改用权重文件明确锁定颈口、眼眶和口腔深处，并在唇缘给出可变形权重。
- `map` 保存参考网格与目标网格之间的对应、对齐、权重和局部拟合信息。`fit --mapping` 会比对两套参考网格的顶点和索引指纹。同一套源中性头和目标模板可以用这份映射批量处理。已有的 v1 映射可以继续读取。重新生成映射即可使用新版特征点引导。带 `--neutral` 的源雕刻与其中性头应处于同一局部坐标系。
- NIF 输出先写副本再重新读取。工具核对选中头部的顶点和三角索引、模板的配件位置、材质、蒙皮及其他数据，再检查是否出现新增翻转或塌陷三角面。输出路径需是新文件。
- `copy` 也接收已经排成目标顶点及三角面顺序的 OBJ，可以加 `--base-tri` 在写出之前检查目标形变。
- `fit --base-tri` 在输出前核对基础 NIF 与主 TRI 的顶点数、三角索引及中性顶点位置。位置可相差整体平移，逐点最大误差和均方根误差分别限于头部包围盒对角线的 0.5% 和 0.1%，以容纳随包发布的接缝微调。检查失败会报告原因并停止导出。
- `verify --base-tri` 重新读取成品，复核同一组条件。`--morph-tri` 对额外的 CharGen 或种族 TRI 验证顶点兼容性，并测试形变。对每个非零 morph，程序分别以 25%、50%、75%、100% 的幅度应用到基础头和成品，检查成品姿态是否新增翻面和塌陷。`--tri` 可单独执行文件结构检查，`--weights` 复核零权重点。组合滑条、部件联动及游戏内导入由实际运行验收。

### 构建

需要 CMake 3.25 或更新、C++23 编译器、Eigen 3.4 或更新及 CGAL 6。Windows 可在 MSVC x64 开发环境中用 Ninja 构建。依赖装在自定义目录时，用 `-DCMAKE_PREFIX_PATH` 指定安装前缀。CMake 按固定提交和哈希获取 nifly，有本地源码缓存时可传 `-DFETCHCONTENT_SOURCE_DIR_NIFLY=<源码路径>`。

```powershell
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/release
ctest --test-dir build/release --output-on-failure
```

CTest 使用 Python 3.9 或更新版本。默认生成三种 SE NIF 拓扑，覆盖 12 条转换路径，并用已知的目标坐标验证形变。检测到本地扫描样本和对应控制文件时也会重跑公开样本。本地只构建工具时可以在配置时传 `-DBUILD_TESTING=OFF`。

### 样本来源

- Lee Perry-Smith / Infinite Realities 的头部扫描，CC BY 3.0。本地样本从 three.js `r169` 的 GLB 提取了三角网格，存于 `.cache/downloads/LeePerrySmith.obj`。[GLB 原件](https://github.com/mrdoob/three.js/blob/r169/examples/models/gltf/LeePerrySmith/LeePerrySmith.glb) · [署名与许可](https://github.com/mrdoob/three.js/blob/r169/examples/models/gltf/LeePerrySmith/LeePerrySmith_License.txt)
- 原版男性头及 TRI、`CitrusFemHead.nif` 和 FaceGen 样本取自 PyNifly 的 Skyrim SE 测试库，存于 `.cache/downloads/`，供本地验证。这份 Citrus 样本的几何是猫人头，用于核对跨拓扑迁移。[PyNifly 测试样本](https://github.com/BadDogSkyrim/PyNifly/tree/118f6047dd4b72ceb7f92f40cb4819887c686f86/tests/tests/SkyrimSE)
- HPH 取自 KouLeifoh 的 SE 1.4 原始发布包。`High Poly Head.esm` 中的 `00KLH_MaleHeadNord` 绑定到 `meshes/KL/High Poly Head/MaleHead.nif`，以及同路径下的 `MaleHead.tri`、`MaleHeadCustomizations.tri`、`MaleHeadRaces.tri`。标准男头及这些资料在 `.cache/standard-heads/hph-1.4-male/`。[原始发布包公开镜像](https://drive.google.com/drive/folders/1V_jcYzwTiKnSv8Dbv-7Z0hh9SWbkn6Bi)

### 标准 Head Part 验证结果

同一份 Lee Perry-Smith OBJ 分别拟合到原版标准男头和 HPH 1.4 标准男头。所有导出均重新读取并核对位置、拓扑、蒙皮、材质、保护区域及 morph。下表的姿态数以单个非零 morph 的四个采样幅度累计。[标准头对比](build/standard-heads/same-source-heads.png) · [矩阵报告](build/standard-heads/verification.txt)

| 目标 | 头部顶点 | 三角面 | 实测姿态 |
| --- | ---: | ---: | --- |
| 原版标准男头 `MaleHeadIMF` | 898 | 1,694 | 表情及口型 176 |
| HPH 1.4 标准男头 `MaleHeadIMF_KLH` | 3,598 | 6,992 | 表情及口型 176，捏脸 528，种族 44 |

原版样本目前配有基础 `malehead.tri`，CharGen 与种族 TRI 可从对应安装补充。HPH 的初次拟合在闭唇口型和部分唇形滑条下有新增翻面，本地配置降低了嘴角附近的拟合权重后通过。[验收清单](.cache/standard-heads/profile.json)

后续女头整头拟合使用用户提供的 UBE U.0.7 原始包。`UBE_AllRace.esp` 的 `00UBE_FemaleHead` 绑定 `FemaleHead_tangent.nif`、`FemaleHead.tri` 和 `FemaleHeadCharGen.tri`。原版目标取自 Vanilla Assets 包，女头的 996 顶点、1,706 三角面与三份配套 TRI 已校验。以同一参考形状封装的原版 NIF 为起点，六条定向转换和两条原版回转均实际写出 NIF。六份成品合计通过 15,056 个离线形变采样。[女头转换验收](build/reference-loop-native-nif/validation-summary.md) · [原版资产发布页](https://www.nexusmods.com/skyrimspecialedition/mods/58425?tab=files&file_id=716634)

### 早期鼻唇诊断

`build/nose-lip-refined/` 记录早期算法诊断，HPH 和 UBE 栏分别用了 Linnea 和 Xiura 角色预设来复现唇鼻偏差。鼻部统计鼻尖、双侧鼻翼和鼻底，唇部统计双侧嘴角和上下唇中点，误差为模型单位下的均方根距离。[放大对比](build/nose-lip-refined/nose-and-lips.png) · [误差明细](build/nose-lip-refined/feature-errors.txt)

| 目标 | 鼻部误差 | 唇部误差 |
| --- | ---: | ---: |
| 原版 | 0.523 → 0.095 | 0.444 → 0.088 |
| HPH | 0.383 → 0.111 | 0.326 → 0.084 |
| UBE | 0.352 → 0.108 | 0.365 → 0.088 |

人中平滑前后，HPH 和 UBE 的相邻面法线夹角变化第 95 百分位分别从 17.81° 降到 10.31°、从 21.40° 降到 9.64°，两套样本各 13 个配对点的输出坐标逐点相同。嘴角抽查仍有少量局部相交。12 条最终输出重新读回后均通过目标元数据、保护点和三角面检查。[过渡复核](build/nose-lip-refined/transition-check.txt) · [相交抽查](build/nose-lip-refined/crossing-check.txt) · [矩阵报告](build/nose-lip-refined/verification.txt)

本机的复测清单在 `.cache/face-feature-review/mouth-checked-profile.json`。该清单给唇部四点加 `mouth` 标签，权重释放唇缘并保护其他区域。用以下命令将相同用例写到新的输出目录。

```powershell
python .\tests\template_matrix.py .\build\release\skyrim-face.exe .\.cache\face-feature-review\mouth-checked-profile.json .\build\nose-lip-recheck
```

下面是早期诊断样本，使用 Citrus 和 FaceGen 核对布局分辨、蒙皮和多形状容器。

Windows x64 Release 构建通过。用本地人脸扫描和 NIF 样本完成了以下往返，文件位于 `.cache/results/`。

| 转换 | 输出 | 读回核对 |
| --- | --- | --- |
| Lee Perry-Smith OBJ → 原版男性头 | `scan_to_vanilla.nif` | 898 顶点、1,694 三角面，358 个顶点移动，529 个零权重点精确匹配模板 |
| 拟合后的原版 NIF → 同拓扑的原版材质模板 | `vanilla_same_topology.nif` | 每个顶点坐标精确匹配源 NIF，三角面顺序匹配目标 |
| 原版头的拟合形变 → Citrus 猫人头 | `vanilla_to_citrus.nif` | 7,111 顶点、13,147 三角面，654 个顶点移动，局部位移限制消除了两处三角面翻转 |

三个输出的三角索引均匹配各自目标。读回后的几何检查发现零新增翻转或退化三角面。下列命令可用缓存的特征点和权重再现人脸扫描用例。

自动验收还检查了原版 TRI 的 898 个顶点、三角索引和 44 个 morph，并确认将它用于 Citrus 头会报顶点数不符。多形状 FaceGen 用例对头部施加了小位移，重新读回后配件及模板元数据匹配。重新加载 `.sfmap` 的 Citrus 成品与直接拟合的成品逐字节相同。

启用开放边界锁定后另跑了一次真人扫描到原版的转换。结果在 `.cache/offline-preview/`，347 个顶点移动，零新增翻转或塌陷。该目录还保存了验证记录及原版头与成品的正侧面几何对比。

```powershell
& .\build\release\skyrim-face.exe fit .cache/downloads/LeePerrySmith.obj .cache/downloads/malehead.nif sample.nif --landmarks .cache/verification/scan_to_vanilla_landmarks.txt --weights .cache/verification/vanilla_face_weights.txt --max-distance 2.8
```

## 项目目标

将外部三角面脸模或 Skyrim 头模的脸型移植到指定的 Skyrim SE/AE 头部模板。输入覆盖外部三角网格、原版头模、High Poly Head（HPH）和 Ultimate Body Enhancer（UBE）2.0。三个输出家族都使用 `.nif`，具体的顶点布局、头部部件和 morph 资源取决于所选模板。

外部输入从三角化 OBJ 开始，目标使用用户选定的 SE/AE 标准 Head Part 中性头，配套 morph 由生效的头部件记录提供。游戏内验收采用与目标模板一致的 Face Part、性别、种族和体重。

## 已有工具

- **HiPoly Head Converter GUI** 已支持把 SE 原版男女常见人类头的 RaceMenu 或 ECE 导出转换成 HPH 1.4，对 `原版 → HPH` 可以作为对照。HPH 作者说明也区分了原版 RaceMenu 滑条预设和 Sculpt 数据，后者需要另外处理。[转换工具作者说明](https://www.nexusmods.com/skyrimspecialedition/mods/92492?tab=description) · [HPH 作者发布页存档](https://archive.vn/ncPnW)
- **Blender + PyNifly** 可以读写 Skyrim NIF 和 TRI。对齐后可以让目标头以顶点组控制 Shrinkwrap 的影响范围，做一个能目测的手工基准。Faceform Wrap 也可以为这一步提供按特征点和多边形选区控制的非刚性拟合。[PyNifly](https://github.com/BadDogSkyrim/PyNifly) · [Blender Shrinkwrap 手册](https://docs.blender.org/UATEST/manual/en/dev/modeling/modifiers/deform/shrinkwrap.html) · [Faceform Wrapping 文档](https://docs.faceform.com/Wrap/Nodes/Wrapping/Wrapping.html)
- **nifly** 提供 C++ NIF 读写和按形状写入顶点坐标的接口。RaceMenu Atelier 中已有以 Head Part 模型为基础、将角色的中性脸顶点写入头模的实现，可用来核对 NIF 输出策略。[nifly 接口](https://github.com/ousnius/nifly/blob/main/include/NifFile.hpp) · [RaceMenu Atelier](https://github.com/rustyoldsword/RaceMenuAtelier)

## 转换路线

| 输入 | 原版 NIF | HPH NIF | UBE NIF |
| --- | --- | --- | --- |
| 外部三角网格 | 拟合到原版模板，细节受原版网格密度限制 | 拟合到 HPH 模板 | 拟合到 UBE 模板，核对颈口和配套部件 |
| 原版 NIF | 同模板可按顶点索引转移 | 建立模板对应，可和现成工具对照 | 建立模板对应 |
| HPH NIF | 建立模板对应，高密度细节会压缩 | 同模板可按顶点索引转移 | 建立模板对应 |
| UBE NIF | 建立模板对应，高密度细节会压缩 | 建立模板对应 | 同模板可按顶点索引转移 |

### 同一模板有相同的顶点顺序时

用已知模板来源、形状标识、顶点数量及三角索引验证顶点对应关系。把源头的变形后位置转换到目标头部形状的局部坐标并写入副本。目标 NIF 提供三角索引、UV、骨权重、分区、材质和节点关系。仅有相同的顶点数时，需要进一步确认顺序和语义对应。

### 原版、HPH 和 UBE 之间建立模板对应

用每套头的中性参考网格标注同一组左右眼角、鼻翼、嘴角和下巴等位置。先对齐中性网格，再为目标顶点记录源中性网格上的对应三角形、重心坐标及局部方向。转换新脸时从源中性头到源变形头提取形变，并把它应用到目标头。首个版本可以插值位移，眼唇等变形较大的位置可用局部变换迁移。每份映射对应一对确定的源、目标模板版本与变体。安装了不同的头模替换或补丁时，按实际参考文件识别或重建映射。[Sumner 与 Popović 的形变迁移论文](https://people.csail.mit.edu/sumner/research/deftransfer/)

### 外部网格拟合到目标模板

用一组对应特征点解决旋转、平移和比例，再由粗到细做非刚性拟合。首个样片可以用带顶点组的 Shrinkwrap，正式实现可试带特征点约束的非刚性 ICP。眼皮、上唇和下唇限制在各自面区，颈口按目标身体参考锁定。只有正脸的输入由模板提供后脑、耳朵及缺失区域。输入采用中性表情可避免把张嘴或闭眼烘焙进脸型。低置信区域留给用户调整特征点或屏蔽投影。[Faceform Wrapping 文档](https://docs.faceform.com/Wrap/Nodes/Wrapping/Wrapping.html) · [Amberg 等人的非刚性 ICP 论文](https://mlanthology.org/cvpr/2007/amberg2007cvpr-optimal/)

如果后续要让脸型更容易通过 RaceMenu 滑条继续编辑，可以用目标 CharGen morph 拟合可表达的部分，再用 Sculpt 记录剩余形变。原始三角网格本身只提供表面形状，表情、口型、眼球、牙齿和妆容需要相应的目标资产。[Skyrim TRI 与 CharGen 说明](https://github.com/BadDogSkyrim/BethesdaLibrary/blob/main/docs/file-formats/morphs-shapekeys.md)

## 输出用途

| 用途 | 需要的资产和验证 |
| --- | --- |
| **RaceMenu Sculpt** | 用匹配的种族、性别、Face Part 和模板导出的 NIF 作容器，更新对应的头部形状。导入时选择同一套 Face Part，按该头部原有资源检查眨眼、张嘴和说话。 |
| **独立 Head Part** | 需要对应 Head Part 配置及绑定到同一顶点顺序的表情、种族和 CharGen TRI。较大造型变形要实测各表情，必要时把目标 TRI 的 morph 也迁移到新脸。 |
| **NPC FaceGen** | 使用该 NPC 已生成的 FaceGen 作容器，匹配生效的 NPC/Head Part 记录、FaceGeom 路径和 FaceTint DDS，再在游戏里核对皮肤和颈缝。 |

UBE 按用户实际安装的版本采集基准头和配套资料，优先核对种族支持、头部形状、TRI、眼口部件及身体颈口。实际安装的眉毛、头饰等也可能需要 UBE 专用适配。[UBE 2.0 发布页](https://www.nexusmods.com/skyrimspecialedition/mods/92989) · [UBE 配件适配作者页](https://www.nexusmods.com/skyrimspecialedition/mods/95568) · [Skyrim Head Part 与 FaceGen 说明](https://github.com/BadDogSkyrim/BethesdaLibrary/blob/main/docs/file-formats/morphs-shapekeys.md)

## 整头拟合与回转验证

标准女头可以用 `tools/wrap_head.py` 迁移整个头部的形状。当两套模板均有标定时，工具先用中性头的定位点及多层截面建立对应，再通过重心坐标读取实际输入相对其中性头的位移。源模型的颧部、下颌和耳周变化由实际输入决定。之后沿表面法向补足细节，保留对应点在面部的位置。目标颈口按开放边界固定。

女头配置对上下眼睑和上下唇分别传形。原版和 HPH 使用配套 TRI 的共同 UV，结合模板深度区分靠近的表面。涉及 UBE 时，各标准头用眼睑边缘和唇缝截面建立对应，再从实际输入网格读取这些部位的形状。

导出前的求解同时约束静止和各 TRI 采样的三角面方向，并尽量缩小顶点修正以及相邻顶点之间的修正差。角度风险集中时，继续检查被局部修正影响的相邻面。对需要更强约束的输入有稳定化处理。最后由 C++ 工具写入标准 Head Part NIF，重读并核对索引、蒙皮、材质、颈口和 TRI。

这条流程使用 Python 的 NumPy 数组、SciPy 稀疏求解和 VTK 三角面查询。回转报告用 Pillow 栅格化统一视角的轮廓。现有 C++ 构建和命令仍可独立使用。

```powershell
python .\tools\wrap_head.py .\build\release\skyrim-face.exe .\profiles\female-heads.json vanilla .\build\reference-loop-native-nif\reference-vanilla.nif hph .\build\wrapped-female.nif
python .\tools\check_head_loop.py .\build\release\skyrim-face.exe .\profiles\female-heads.json .\build\reference-loop-check --native-input .\build\reference-loop-native-nif\reference-vanilla.nif
```

清单中 `reference` 指向三角 OBJ 或 NIF 及其 `landmarks`。它提供比较坐标，横向为 X、正面为 +Y、向上为 +Z。`templates` 下为 `vanilla`、`hph` 和 `ube` 分别填入 `neutral`、`shape`、同名定位点及 `tri` 列表，首项为与标准头匹配的主 TRI。已确认模板和参考共用坐标和单位时，可设置 `same_frame` 为 `true`，保留该坐标系。可用 `refinement` 调整贴近源表面的程度，并用 `pose_samples` 增加单项形变的采样密度。

处理包含多个形状的 FaceGen NIF 时，用 `skyrim-face inspect` 查找头部网格的块编号，再给 `wrap_head.py` 加 `--source-shape <block>`。头部顶点索引和三角面必须与源家族模板对应，三角面的排列可以不同。

眼唇标定在源和目标各自的 `features` 下配置。`eyelids` 每行给出一侧眼睑截面的 X、上睑边缘的 Y 和 Z、下睑边缘的 Y 和 Z，按 X 递增，并在共同坐标下标定。`lip_half_width` 给出嘴唇截面使用的半宽。确认两套主 TRI 使用同一眼口 UV 布局时，可填写相同的 `uv_group`。[女头标定清单](profiles/female-heads.json)包含当前三套标准女头的标定值。使用前，请准备清单指向的 NIF、TRI 和参考网格。路径相对于清单文件。文中的 `build/` 结果由相应的本地验证生成。

闭环脚本的每个后续转换都读取上一跳实际生成的 NIF。`--native-input` 指定实际起始原版 NIF，报告以该头的几何为基准，计算同一坐标下的双向表面距离和正面、45°、侧面轮廓重合率。若原版女头 NIF 资产缺少，可加 `--reference-layout` 检查回到参考顶点布局的 OBJ 几何。

新版以原参考女头和另一个原版拓扑 FaceGen 女头为输入。两者分别执行六条实际 NIF 路线，报告比较各自源头、旧成品和新成品，并记录眼唇、回转和局部相交结果。[双样本转换回归](build/face-fit-v2/validation-summary.md)

形变求解的独立回归可用以下命令运行。

```powershell
$env:PYTHONPATH = "$PWD/tools"
python .\tests\pose_fit.py
```

## 实际模板验收

用 `tests/template_matrix.py --standard-heads` 验收已配置的原版、HPH 和 UBE 标准头。清单中的路径相对于清单文件。`neutral` 指向当前 `HDPT` 使用的中性 NIF，`tri` 数组首项为带匹配基础网格的表情 TRI，可继续列出 CharGen、种族和其他形变 TRI。`sculpt` 可选，用于增加同一变体的 NIF 输入路线。脚本会报告缺少资产的家族。多形状文件使用 `inspect` 查块编号，再填写 `neutral_shape` 和 `sculpt_shape`。特征点可从 `extract` 导出的 OBJ 取得，编号从 `0` 开始。`landmarks` 的同名项会形成配对。

```json
{
  "external": {"mesh": "scan.obj", "landmarks": {"left_eye": 0, "right_eye": 1, "nose": 2}},
  "templates": {
    "vanilla": {
      "neutral": "vanilla/malehead.nif",
      "tri": ["vanilla/malehead.tri", "vanilla/maleheadchargen.tri", "vanilla/maleheadraces.tri"],
      "landmarks": {"left_eye": 0, "right_eye": 1, "nose": 2}
    }
  }
}
```

示例顶点编号需换成文件实际编号。可给目标配置 `weights` 和 `max_distance`，矩阵脚本默认锁定拟合时的开放边界。需要拟合唇缘时，在 `mouth_landmarks` 列出嘴角和上下唇中点对应的名称，并通过权重释放对应唇缘。脚本会生成各路线的 NIF、可复用映射和 `verification.txt`。每条路线都需要在离线核对中通过，并实际移动至少一个顶点。

```powershell
python .\tests\template_matrix.py .\build\release\skyrim-face.exe .\templates.json .\build\game-check --standard-heads
```

工作区中已配置 `.cache/standard-heads/profile.json` 作为标准头回归清单。指定 `SFC_REAL_TEMPLATE_MANIFEST` 的构建会将标准头矩阵加入 CTest。需要保留产物时，可以显式传入一个新的输出目录。

```powershell
cmake -S . -B build/release -DSFC_REAL_TEMPLATE_MANIFEST="$PWD/.cache/standard-heads/profile.json"
ctest --test-dir build/release --output-on-failure
```

### 游戏内交接

`build/standard-heads/obj_to_vanilla.nif` 和 `obj_to_hph.nif` 是基础 Head Part 的 NIF 副本。验证时可建独立的测试模组，把成品放到生效 `HDPT` 的模型路径，沿用该记录原有的 TRI 和配套部件。选择与模板匹配的性别、种族和 Face Part，检查捏脸滑条、眨眼、说话、张嘴以及眼口部件和颈缝。

如果要通过 RaceMenu Sculpt 导入，使用同一 Face Part 的导出作为容器，并先验证头部形状名称、顶点序和局部坐标。中性头仍用于建立拟合对应，Sculpt 容器用于承载拟合后的几何。游戏内确认导入和滑条表现后，再决定如何发布或应用给角色。[RaceMenu Sculpt 说明](https://www.nexusmods.com/skyrim/mods/29624?tab=description)

工具以 C++23/CMake 配合 nifly 构建。本地测试素材来自公开样本、用户安装的游戏和模组或用户导出的 NIF。直接链接 nifly 的发布方式需考虑其 GPL-3.0 许可。[nifly 许可](https://github.com/ousnius/nifly/blob/main/LICENSE) · [FaceGen TRI 格式说明](https://facegen.com/dl/sdk/doc/manual/fileformats.html)
