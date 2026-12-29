# Build environment for the Linux package: Rocky Linux 9 (glibc 2.34), so the program also runs
# on newer distributions.
FROM rockylinux:9
RUN dnf -y -q install epel-release dnf-plugins-core && dnf config-manager --set-enabled crb && \
    dnf -y -q install gcc-c++ cmake make pkgconf-pkg-config gtk3-devel libX11-devel libXext-devel \
      libXcomposite-devel libXdamage-devel mesa-libEGL-devel mesa-libGL-devel libglvnd-devel \
      mesa-dri-drivers python3-pip && \
    pip3 -q install pytest numpy
