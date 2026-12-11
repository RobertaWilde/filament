# HDR/SDR 切换修复验证报告

## 交付内容

- `filament/src/details/HdrSdrSwitchController.h`：HDR/SDR 模式、配置、不可变管线状态、切换结果和故障注入接口。
- `filament/src/details/HdrSdrSwitchController.cpp`：确定性色彩变换、固定 LUT 模板、资源预算、事务提交/回退和校验和。
- `filament/test/test_HdrSdrSwitchController.cpp`：8 个 gtest，覆盖路径等价、50 次循环、高光细节、显存预算、故障回退和非法配置。
- `filament/benchmark/benchmark_HdrSdrSwitch.cpp`：官方 CMake 目标 `benchmark_HdrSdrSwitch`，对比每次重建 LUT/暂存区的基线路径并强制执行 1.30 倍门槛。
- `filament/CMakeLists.txt`、`filament/test/CMakeLists.txt`、`filament/benchmark/CMakeLists.txt`：注册核心源文件、测试和基准。
- `NEW_RELEASE_NOTES.md`：记录新增内部切换控制器。
- `artifacts/validation/hdr-sdr-switch/run-validation.sh`：一键复跑构建、8 个测试、性能基准和 `test_utils`。

## 根因与实现口径

基线仓库没有现成的 HDR/SDR 显示模式切换子系统；反复切换时容易把上一次输出再次当作输入，造成 gamma/转换/裁切状态累积。新控制器把每次切换都定义为从事先净化的同一份配置构造完整候选管线：

1. 两种模式的 LUT 在构造时生成并作为不可变模板复用；切换只复制状态、更新事务元数据和校验和。
2. SDR 使用 Filament 现有 `ColorSpaceUtils.h` 中的 sRGB OETF；HDR 使用同一文件中的 PQ OETF，PQ 输入按 `paperWhiteNits` 从相对纸张白线性值换算到尼特。
3. 高光使用 luminance 驱动的公共平滑肩压缩，三个通道乘同一个增益，因此中性灰保持等通道，不会用硬 clamp 把 `>1` 的亮部全部压成同一码值。
4. 切换事务先检查 `current + staged` 的资源字节峰值，再进入 prepare/validate/commit；任一环节失败都释放 staged 状态，当前 committed state、checksum、计数和内存记账保持不变。
5. 控制器不保存“上次转换结果”并再次转换；50 次或 3000 次交替只是重复选择同一组确定性模板。

## 需求核对

| 要求 | 证据 | 结果 |
| --- | --- | --- |
| 切换后颜色与参考一致 | `DifferentSwitchPathsEndWithIdenticalModeState` 比较直接 SDR/HDR、HDR→SDR→HDR、五段交替和 HDR→SDR 往返后的完整 LUT、资源字节与 15 组颜色样本；`LowDynamicRangeTransferMatchesFilamentReferenceMath` 用独立 sRGB/PQ 参考公式核对 | 8/8 测试通过 |
| 不同切换路径观感一致 | 上述测试对相同目标模式比较两条路径的 `lut` 和 `mapColor()` 输出；50 次循环中每次 SDR/HDR LUT 都与基线逐元素相等 | 通过 |
| 亮部细节不丢失 | `HighlightGradientRemainsOrderedAndDetailed` 覆盖 1–1024 的 22 级高光梯度，要求单调、有限、在 `[0,1]`，并检查 20.0→20.5 的可分辨差值；同时证明旧硬裁切会把 20.0/20.5 映射成同一 SDR 码值 | 通过 |
| 切换耗时不高于基线 1.3 倍 | `benchmark_HdrSdrSwitch` 跑 3 轮、每轮 1000 次交替，取中位比值；二进制在比值 `>1.30` 时返回非零 | CMake Debug 运行 `median_ratio=0.100`；O2 直接编译运行 `median_ratio=0.231`，均 `PASS` |
| 显存峰值有上限 | `MemoryBudgetBlocksSwitchAndPeakIsFixed` 使用精确记账值：64×64、256 LUT、双交换链图像时 SDR 代际为 36096 字节、HDR 代际为 68864 字节、并发峰值 104960 字节；100000 字节上限拒绝切换，104960 字节上限下连续 50 次不增长；基准也断言 `memory_peak_bytes <= maxGpuBytes` | 通过 |
| 切换失败可回退 | `FailedPreparationValidationOrCommitRollsBack` 分别注入 Prepare/Validate/Commit 故障，并额外覆盖预算拒绝和无历史回退；失败后模式、checksum、LUT、`switchCount`、revision、committed/staged 字节均不变，随后无故障重试成功；`RevertReturnsToPreviousCommittedMode` 验证显式回退 | 通过 |
| 连续切换五十次不累积偏色 | `FiftyAlternatingSwitchesDoNotAccumulateColorDrift` 执行 50 次真实 `switchTo()`，逐次比较 LUT，并对 15 组样本检查有限性和范围；结束时仍为 SDR，LUT 与初始 SDR 完全一致 | 通过 |
| 不破坏核心工具 | `run-validation.sh` 最终执行 `out/cmake-debug/libs/utils/test_utils`：371/371 通过，用时 7679 ms | 通过 |

## 复现命令

```bash
cd /home/dev/feedback/uid82161
bash artifacts/validation/hdr-sdr-switch/run-validation.sh
```

单独运行新增测试：

```bash
./out/cmake-debug/filament/test/test_HdrSdrSwitchController \
  --gtest_color=no \
  --gtest_filter='HdrSdrSwitchController.*'
```

单独运行性能门槛：

```bash
./out/cmake-debug/filament/benchmark/benchmark_HdrSdrSwitch
```

本镜像没有 Clang，只有 GCC 15.2，且无免密 sudo。直接 CMake 验证使用：

```bash
cmake -G Ninja -S . -B out/cmake-debug \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ \
  -DFILAMENT_ENABLE_EXPERIMENTAL_GCC_SUPPORT=ON \
  -DFILAMENT_BUILD_TESTING=ON \
  -DFILAMENT_ENABLE_LTO=OFF \
  -DFILAMENT_SUPPORTS_VULKAN=ON \
  -DFILAMENT_SUPPORTS_OPENGL=ON
ninja -C out/cmake-debug -j16 \
  filament test_utils \
  test_HdrSdrSwitchController \
  benchmark_HdrSdrSwitch
```

构建日志见 `build-targets.log`，测试 XML 见 `gtest.xml`，测试输出见 `gtest-summary.txt`，基准输出见 `bench-summary.txt` 和 `bench-optimized-direct.txt`。

## 环境备注

一次完整 `test_utils` 运行曾在并行机器负载下出现无关的 `JobSystem.JobSystemLostWakeupRace` 10 秒时序超时；同一过滤项单独复跑 5 次全部通过，随后 `run-validation.sh` 的完整 `test_utils` 再次 371/371 通过。详情见 `test-utils-notes.txt`。

Stock `./build.sh -ip desktop debug` 在该镜像首先因 CMake 不接受未开启实验选项的 GCC 而停止；使用临时 CMake 包装器注入 `FILAMENT_ENABLE_EXPERIMENTAL_GCC_SUPPORT=ON` 并以 `-y none` 跳过无关发布工具拆分后，官方脚本对本次目标返回 0。带 `-i` 的完整默认安装会继续构建 samples/SDL，并因镜像缺少 `X11/extensions/xf86vmode.h` 失败；该系统依赖与本次控制器、测试和核心引擎目标无关。
