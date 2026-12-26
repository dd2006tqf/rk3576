#pragma once
namespace iv {
inline constexpr const char* publicBatchUsage=
    "iv_eval --model 螺母参考模型目录 --manifest metal_nut.csv或上游metrics.json --image-root test目录 --out 新目录";
int publicBatch(int argc,char** argv);
}
