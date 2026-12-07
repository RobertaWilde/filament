# SH 探针压缩与重建 — 实施计划

## 需求拆解
1. 球谐系数压缩：按带数截断（bands 0..3）+ 量化（可配置位宽、溢出饱和）
2. 重建：量化反算 + 截断带补 0，运行期轻量
3. 边界连续性：探针网格共享量化 scale（网格级而非单探针级），支持加权混合重建，消除接缝发黑
4. 重建误差评估：系数空间 RMSE + 方向域 RMSE/PSNR；输出「探针-带数-量化参数-重建误差」表
5. 烘焙后评估：cmgen 烘焙 SH 后自动跑评估并打印表
6. 性能：1 万探针重建 < 50ms（release 基准测试/计时断言）
7. 边界用例：band=0、全 0 系数、跨接缝、量化溢出

## 文件
- 新增 libs/ibl/include/ibl/SHCompression.h（自包含头）
- 新增 libs/ibl/src/SHCompression.cpp
- 新增 libs/ibl/test/test_SHCompression.cpp（gtest，含 4 类边界 + 10k 计时）
- 改 libs/ibl/CMakeLists.txt（加入新文件 + test 目标）
- 改 tools/cmgen/src/cmgen.cpp（--sh-compress-eval，烘焙后评估表）

## 验证（AGENTS.md verification_protocols）
- ./tools/reorganize-headers/run.py
- 增量 ninja 构建 test_ibl / cmgen
- 运行 test_ibl 全用例
