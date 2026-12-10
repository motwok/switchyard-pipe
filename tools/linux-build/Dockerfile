# SPDX-License-Identifier: AGPL-3.0-or-later
# Local Linux build environment, same toolchain as the CI runners (Ubuntu 22.04, GCC 12).
FROM ubuntu:22.04
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        g++-12 gcc-12 ninja-build git curl ca-certificates zip unzip tar pkg-config \
        gettext locales python3 python3-pip iproute2 systemd \
        dpkg-dev rpm file \
    && update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-12 100 \
    && update-alternatives --install /usr/bin/g++ g++ /usr/bin/g++-12 100 \
    && update-alternatives --install /usr/bin/gcov gcov /usr/bin/gcov-12 100 \
    && sed -i 's/^# *de_DE.UTF-8/de_DE.UTF-8/' /etc/locale.gen && locale-gen \
    && rm -rf /var/lib/apt/lists/*
RUN pip3 install --no-cache-dir "cmake==4.3.*" "gcovr==8.*" "clang-format==22.1.*"
RUN git clone --filter=blob:none https://github.com/microsoft/vcpkg /opt/vcpkg && /opt/vcpkg/bootstrap-vcpkg.sh -disableMetrics
ENV VCPKG_ROOT=/opt/vcpkg
WORKDIR /src
