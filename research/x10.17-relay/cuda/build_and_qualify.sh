#!/usr/bin/env bash
# Stages the relay sources on the Windows CUDA build host and runs rp050_build.py there.
# Host, key and paths come from the environment; nothing private is committed.
#   X10_SSH_HOST     user@host of the CUDA build machine
#   X10_SSH_KEY      ssh private key for that host
#   X10_RELAY_STAGE  local directory with source/{swap_sm86.relay.cu,mean_c29.relay.cu,tail_pipeline.hpp}
#                    and rp050_build.py, rp050_qualify.py
#   X10_REMOTE_ROOT  the rp-047 root on the build host, Windows form (C:\...\rp-047)
#   X10_REMOTE_ENV   the toolchain environment script on the build host (environment.cmd)
#   X10_REMOTE_PY    python.exe on the build host
set -euo pipefail
K=${X10_SSH_KEY:?set X10_SSH_KEY}
H=${X10_SSH_HOST:?set X10_SSH_HOST=user@host}
S=${X10_RELAY_STAGE:?set X10_RELAY_STAGE}
RW=${X10_REMOTE_ROOT:?set X10_REMOTE_ROOT}
ENVCMD=${X10_REMOTE_ENV:?set X10_REMOTE_ENV}
PY=${X10_REMOTE_PY:?set X10_REMOTE_PY}
R=${RW//\\//}
O=(-i "$K" -o IdentitiesOnly=yes -o BatchMode=yes -o ConnectTimeout=10)
ssh "${O[@]}" "$H" "if not exist $RW\\build\\relay-src mkdir $RW\\build\\relay-src"
scp -q "${O[@]}" "$S/source/swap_sm86.relay.cu" "$S/source/mean_c29.relay.cu" "$S/source/tail_pipeline.hpp" "$H:$R/build/relay-src/"
scp -q "${O[@]}" "$S/rp050_build.py" "$S/rp050_qualify.py" "$H:$R/build/"
ssh "${O[@]}" "$H" "cmd /c \"call $ENVCMD && cd /d $RW\\build && $PY rp050_build.py\""
