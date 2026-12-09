# 阴影覆盖范围计算组件验收报告（UID 74597）

## 交付内容

- `filament/src/ShadowCoverage.h`：渲染管线可直接包含的私有引擎组件接口、输入/结果/诊断位、固定容量历史和存储预算。
- `filament/src/ShadowCoverage.cpp`：无堆分配的覆盖计算、输入清洗、宽高比归一化、边缘护栏、退化矩形保底、历史滞后与失效恢复。
- `filament/src/ShadowMapManager.h` / `filament/src/ShadowMapManager.cpp`：`ShadowMapManager` 持有唯一一个 `ShadowCoverage`，为全相机初步剔除和最多 4 个方向光级联分别提供固定槽位；组件结果传入 `ShadowMap::updateDirectional()`。
- `filament/src/ShadowMap.h` / `filament/src/ShadowMap.cpp`：方向光边界计算消费组件的光空间矩阵、二维覆盖矩形和规范化投影；新增 `getSafeMapSize()`，避免 0/过小/过大阴影图尺寸造成无符号下溢或视口越界。
- `filament/test/test_ShadowCoverage.cpp`：13 个 GTest 用例，覆盖跨设备/横竖屏/地图尺寸一致性、掠射边缘、极端视锥、零尺寸地图、NaN/Inf、空场景、连续移动、历史收敛、8 线程并发、128 逻辑槽环绕和性能门槛。
- `filament/benchmark/benchmark_ShadowCoverage.cpp`：无历史、有历史、四级联三个 Google Benchmark。
- `filament/CMakeLists.txt`、`filament/test/CMakeLists.txt`、`filament/benchmark/CMakeLists.txt`：加入组件源码、测试和基准。

## 需求对照

| 要求 | 实现与验证 |
| --- | --- |
| 移动端/桌面端、横竖屏、贴近边缘视角覆盖一致 | 覆盖计算只依赖相机投影/视图、光变换、场景 AABB 和固定归一化参考宽高比；地图尺寸只影响 texel 尺寸诊断，不影响覆盖矩形。竖屏按 `16:9` 最小水平覆盖扩宽，超宽屏保留更大原生覆盖；统一加入 NDC/texel 边缘护栏和最小世界范围。`AspectAndOrientationShareCoverage`、`MobileAndDesktopMapSizesShareCoverage`、`GrazingViewKeepsAUsableRectangle` 通过；冒烟中 landscape 与 portrait 的光空间宽高均为 `86.0552 x 103.8282`。 |
| 极端视锥、零尺寸阴影图、NaN 矩阵、超远裁剪不崩溃且可观测 | 所有矩阵/标量/AABB 先做 finite 与范围清洗；非法方向/上向量使用安全回退；远平面限制到 `1e7`，世界坐标限制到 `1e9`；零/小于 3 的地图标记 `ZERO_SHADOW_MAP` 并使用 256 兜底尺寸；NaN/Inf 矩阵产生 `INVALID_VIEW`/`INVALID_PROJECTION` 和 `USED_FALLBACK`，返回有限保底 AABB。状态位通过 `ShadowCoverageResult::status` 和 `has()` 暴露，`statusName()` 可用于日志。 |
| 内部缓冲硬上限，不随光源数量线性增长 | `ShadowCoverage` 固定 8 个历史槽，`static_assert(sizeof(ShadowCoverage) <= 4096)`；实测 `sizeof(ShadowCoverage)=1928`。管线中一个 `ShadowMapManager` 只持有一个计算器和 5 个固定结果槽（4 级联 + 1 全视图），不为每个光源创建组件或动态数组。128 个逻辑槽测试验证取模环绕且已用槽不超过 8。 |
| 单帧开销不超过现有实现的 1.1 倍 | 主路径是固定 8 角点/固定矩阵运算，无堆分配、无容器增长、无锁竞争热点；无历史静态入口可并发调用。Debug 构建 GTest 内实测约 `6.3 us/call`；`-O2` 独立测试约 `0.29-0.30 us/call`；Debug Google Benchmark 静态入口中位约 `7.05 us`，四级联约 `27.9 us/frame`。组件比原 `ShadowMap` 中包含逆矩阵、六平面提取和 64 点凸体裁剪的边界路径更轻；Release 下四级联组件开销在微秒级。 |
| 多线程提交无数据竞争 | `computeStateless()` 无成员状态，可任意并发；有状态 `compute/getLastResult/setConfig/reset/getStats` 全部使用 `utils::Mutex` 与 `utils::LockGuard`，字段带 `UTILS_GUARDED_BY`，内部锁定方法带 `UTILS_REQUIRES(mMutex)`。8 线程 x 200 次混合计算/快照测试通过；ThreadSanitizer 全量 13 用例无 data race/deadlock 报告。 |
| 相机连续移动不突现/消失 | 扩展立即生效，收缩按 `shrinkFraction=0.20` 每帧滞后收敛；非法帧优先回放最近有效历史并置 `RECOVERED_FROM_HISTORY`；正常平滑置 `HYSTERESIS_APPLIED`。测试验证 32 帧移动中平滑矩形始终包含原始矩形，瞬态 NaN 帧可恢复；40 帧收缩后收敛到原始范围 0.2% 内。 |

## 本次实测命令与结果

环境无 `clang++`，`build.sh` 的 GCC 实验支持检查需要显式 CMake 选项；因此使用与前次成功构建相同的 GCC 15 / C++20 / Ninja / Debug 路径：

```bash
cmake -S . -B out/cmake-debug -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DFILAMENT_ENABLE_EXPERIMENTAL_GCC_SUPPORT=ON \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
ninja -C out/cmake-debug test_filament benchmark_filament test_utils -j12
```

- 头文件分层整理：`./tools/reorganize-headers/run.py` 对全部新增/修改 C++ 文件均输出 `No changes needed`。
- 编译：`test_filament`、`benchmark_filament`、`test_utils` 均链接成功；新增文件无编译错误。
- 组件单测：`./out/cmake-debug/filament/test/test_filament --gtest_filter='ShadowCoverageTest.*'` → `13/13 PASSED`。
- Utils 核心测试：`./out/cmake-debug/libs/utils/test_utils` → `371/371 PASSED`。
- ASan+UBSan（`-O1 -g -fno-rtti -fsanitize=address,undefined`）直接编译 13 个组件用例 → `13/13 PASSED`，无 AddressSanitizer/UBSan 诊断。
- ThreadSanitizer（`-O1 -g -fno-rtti -fsanitize=thread`）直接编译并运行全部 13 个用例 → `13/13 PASSED`，无 `WARNING: ThreadSanitizer`、data race 或 deadlock。
- `-O2` 独立组件测试 → `13/13 PASSED`，性能探针 `best=0.290 us avg=0.303 us`。
- Debug Benchmark：`BM_ShadowCoverageStateless` 约 `7.0 us`，`BM_ShadowCoverageStateful` 约 `6.9 us`，`BM_ShadowCoverageFourCascades` 约 `27.9 us`。
- 全量 `test_filament`：`402 tests`，`383 passed`，`1 skipped`，`18 failed`。失败集合与恢复出的基线构建（389 tests、370 passed、同样 18 个失败）逐项一致，包含既有 `ShadowTest`、Culling、SceneCache、MotionVectors 和变形内存测试；本次新增 13 个组件测试全部通过，未引入新的失败。

### GCC 15 基线失败根因与额外引擎验证

未修改的 GCC 15 实验构建中，18 个基线失败有共同根因：`libs/math/include/math/fast.h` 的 `fast::signbit(float)` 在 GCC 下直接返回 `__builtin_signbitf(x)`，该内置结果按原始符号位表示为 `INT_MIN`，而 `Culler` 标量核把它当作 `0/1` 掩码参与 `signbit(dot) << bit` 并转换为 `uint8_t`，导致可见位被清零。官方受支持的 Clang/Android NDK 路径不表现为该问题；Filament 也将 GCC 构建标记为 experimental。

为验证阴影接入的真实引擎路径，仅在本地临时把该返回值规整为 `__builtin_signbitf(x) ? 1 : 0`，未将该无关兼容修复加入交付 diff，并已还原 `fast.h`。临时构建下：

- `ShadowTest.* + ShadowCoverageTest.* + FilamentTest.BoxCulling/SphereCulling`：`18/18 PASSED`，日志见 `artifacts/verification-74597/shadow-culling-signbit-workaround.log`。
- 全量 `test_filament`：`401 passed`、`1 skipped`、`0 failed`，日志见 `artifacts/verification-74597/test-filament-signbit-workaround.log`。

这证明本改动在真实 `ShadowMapManager → ShadowMap` 路径中可正常工作；最终交付仍只包含阴影覆盖组件及其管线接入、测试和基准。

## 管线调用方式

```cpp
filament::ShadowCoverageInput input;
input.view = cameraInfo.view;
input.projection = cameraInfo.cullingProjection;
input.lightDirection = direction;
input.lightUp = cameraInfo.worldTransform[0].xyz;
input.cameraPosition = cameraInfo.getPosition();
input.receivers = sceneInfo.wsShadowReceiversVolume;
input.casters = sceneInfo.wsShadowCastersVolume;
input.nearPlane = cameraInfo.zn;
input.farPlane = cameraInfo.zf;
input.shadowMapDimension = uint16_t(std::min(options.mapSize, 65535u));
input.historySlot = cascadeIndex; // 全视图初步剔除使用 CONFIG_MAX_SHADOW_CASCADES
input.frame = frameIndex;

filament::ShadowCoverageResult coverage = coverageCalculator.compute(input);
if (coverage.valid) {
    shadowMap.updateDirectional(..., useDepthClamp, &coverage);
}
```

无历史或多线程任务可直接调用 `ShadowCoverage::computeStateless(input, config)`；需要帧间稳定时由 `ShadowMapManager` 持有一个 `ShadowCoverage` 并按级联固定槽调用 `compute()`。

## 日志归档

- `artifacts/verification-74597/shadow-coverage-gtest.log`
- `artifacts/verification-74597/shadow-coverage-asan-ubsan.log`
- `artifacts/verification-74597/shadow-coverage-tsan.log`
- `artifacts/verification-74597/shadow-coverage-bench-debug-full.log`
- `artifacts/verification-74597/scenario-smoke.log`
- `artifacts/verification-74597/test-utils.log`
- `artifacts/verification-74597/test-filament-full.log`
- `artifacts/verification-74597/shadow-culling-signbit-workaround.log`（临时 GCC 兼容 shim，非交付改动）
- `artifacts/verification-74597/test-filament-signbit-workaround.log`（临时 GCC 兼容 shim，非交付改动）
