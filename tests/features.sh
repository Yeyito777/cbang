#!/bin/sh
set -eu
export CBANG=${CBANG:-$PWD/cbang}
export CBANG_NO_BACKGROUND_BUILD=1
failed=
for feature in stack scheduler generics modules startup migrations islands devices x11 terminal recovery collections dump decode opus mic sound upgrade window-rate numeric unsafe pointers files-later parallel-affine composition gpu-backends gpu-counted gpu-strips gpu-uniform gpu-reuse gpu-prepare gpu-backlog gpu-shot gpu-workgroup cuda; do
    echo "== $feature"
    sh "tests/$feature.sh" || { echo "FAIL: $feature"; failed="$failed $feature"; }
done
[ -z "$failed" ]
