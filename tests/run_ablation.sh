#!/bin/sh
# 姿态评估 PC 测试与消融实验（任务 E）
#
# 默认用 gcc：
#   sh tests/run_ablation.sh
# 本机若只有 TinyCC：
#   CC=tcc TCC=/path/to/tcc.exe sh tests/run_ablation.sh
#
# 会依次重新编译并运行 6 组配置：默认 / 关闭滤波 / 关闭多帧确认 /
# 置信度门限 0.2 / 0.3 / 0.4，输出对照表供论文消融实验使用。
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

SRCS="main/pose_features.c main/pose_filter.c main/pose_fsm_common.c \
      main/pose_fsm_squat.c main/pose_fsm_pushup.c main/pose_fsm_plank.c \
      main/pose_eval.c main/mock_pose_source.c tests/pose_eval_test.c"
INCS="-I main -I tests"
OUT="tests/pose_eval_test_bin"

CC=${CC:-gcc}
EXTRA=""
LIBS="-lm"
STD="-std=c11"
if [ "$CC" = "tcc" ]; then
    TCC_BIN=${TCC:-tcc}
    CC="$TCC_BIN"
    # TinyCC 0.9.27 不支持 C11 _Static_assert，也不接受 -std=c11
    EXTRA="-D_Static_assert(x,y)="
    LIBS=""
    STD=""
fi

run_variant() {
    label=$1
    defs=$2
    echo ""
    echo "############ $label ############"
    # shellcheck disable=SC2086
    $CC $STD -Wall -Wextra $EXTRA $INCS $defs $SRCS $LIBS -o "$OUT"
    "$OUT" | tail -n 4
}

run_variant "default (all filters on, kp>=0.3)" ""
run_variant "ablation: filter OFF" "-DAPP_CFG_EVAL_FILTER_ENABLED=0"
run_variant "ablation: multi-frame confirm OFF" "-DAPP_CFG_EVAL_MULTI_FRAME_CONFIRM=0"
run_variant "ablation: confidence gate 0.2" "-DAPP_CFG_EVAL_KP_SCORE_OVERRIDE=0.2f"
run_variant "ablation: confidence gate 0.3" "-DAPP_CFG_EVAL_KP_SCORE_OVERRIDE=0.3f"
run_variant "ablation: confidence gate 0.4" "-DAPP_CFG_EVAL_KP_SCORE_OVERRIDE=0.4f"

echo ""
echo "All variants built and executed. Full per-case output:"
$CC $STD -Wall -Wextra $EXTRA $INCS $SRCS $LIBS -o "$OUT"
"$OUT"
