# SPDX-License-Identifier: GPL-3.0-or-later
# Pinned Linux release build environment for the Ubuntu 22.04 / glibc 2.35
# qualification. The base digest pins CUDA 13.5.1 (toolkit 13.5.79) and
# Ubuntu 22.04; direct build-tool packages are pinned to the versions verified
# by the DIST-001 receipt.
FROM docker.io/nvidia/cuda:13.5.1-devel-ubuntu22.04@sha256:45a781aa4eba7fee37221327b9f1b07cb1ed4c796c54041ece74c9566e5c3122
ENV DEBIAN_FRONTEND=noninteractive
ENV LC_ALL=C.UTF-8
ENV TZ=UTC
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      build-essential=12.9ubuntu3 \
      cmake=3.22.1-1ubuntu1.22.04.2 \
      ninja-build=1.10.1-1 \
      git=1:2.34.1-1ubuntu1.20 \
      python3=3.10.6-1~22.04.1 \
      python3-venv=3.10.6-1~22.04.1 \
      zstd=1.4.8+dfsg-3build1 \
      ca-certificates=20261130ubuntu0.22.04.1 \
      file=1:5.41-3ubuntu0.1 \
      rsync=3.2.8-0ubuntu0.22.04.1 \
      bzip2=1.0.8-5ubuntu0.1 \
      xz-utils=5.2.5-2ubuntu1.2 \
 && rm -rf /var/lib/apt/lists/*
