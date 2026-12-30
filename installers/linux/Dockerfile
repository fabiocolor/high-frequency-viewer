# Build environment for the Linux package: Rocky Linux 8 (glibc 2.28) with static libstdc++ and
# libgcc, so the program runs on Rocky Linux 8 and newer distributions.
FROM docker.io/library/rockylinux:8
RUN dnf -y -q install epel-release dnf-plugins-core && dnf config-manager --set-enabled powertools && \
    dnf -y -q install gcc-toolset-13-gcc-c++ cmake make pkgconf-pkg-config gtk3-devel libX11-devel \
      libXext-devel libXcomposite-devel libXdamage-devel mesa-libEGL-devel mesa-libGL-devel \
      libglvnd-devel mesa-dri-drivers python3.11 python3.11-pip && \
    python3.11 -m pip -q install pytest numpy
ENV PATH="/opt/rh/gcc-toolset-13/root/usr/bin:${PATH}"
