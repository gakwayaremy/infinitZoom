FROM ubuntu:26.04
ARG TARGETARCH
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates curl unzip clang lld llvm pkg-config file dpkg-dev \
    libwayland-dev libxkbcommon-dev libxcb1-dev libxcb-randr0-dev libfreetype-dev libharfbuzz-dev libfontconfig-dev libdbus-1-dev \
    libgtk-3-dev libwebkit2gtk-4.1-dev libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev librsvg2-dev \
    libx11-dev libxcomposite-dev libxext-dev libxfixes-dev \
    gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-plugins-ugly gstreamer1.0-libav gstreamer1.0-x gstreamer1.0-pipewire glib-networking \
    mesa-vulkan-drivers xvfb xauth openbox picom xdotool imagemagick x11-utils dbus-x11 pulseaudio pulseaudio-utils ffmpeg python3 sqlite3 nodejs zenity \
    && rm -rf /var/lib/apt/lists/*
RUN set -eu; \
    case "$TARGETARCH" in \
      arm64) blood=arm64; blood_sum=ad4bcbe4fe12e65ca046b0d20f3ee0da6071c7149c9a466cf1626da9133971a8; wgpu=aarch64; wgpu_sum=015fcdf1dbae82e614a783cc38017e5399ae0927a889fe9b69c9b664bc61b47a;; \
      amd64) blood=x86_64; blood_sum=cf8ed8424b7a6bf28425c3464ba9f4d4c005bd0a3c424a14df612ece0e28878a; wgpu=x86_64; wgpu_sum=95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a;; \
    esac; \
    curl -fsSL -o /tmp/blood.tar.gz "https://github.com/anomalyco/blood/releases/download/v0.0.27/blood-0.0.27-linux-$blood.tar.gz"; \
    echo "$blood_sum  /tmp/blood.tar.gz" | sha256sum -c; \
    mkdir -p /opt/blood; tar -xzf /tmp/blood.tar.gz -C /opt/blood; \
    curl -fsSL -o /tmp/wgpu.zip "https://github.com/gfx-rs/wgpu-native/releases/download/v29.0.1.1/wgpu-linux-$wgpu-release.zip"; \
    echo "$wgpu_sum  /tmp/wgpu.zip" | sha256sum -c; \
    unzip -q /tmp/wgpu.zip -d /usr/local; ldconfig; rm /tmp/blood.tar.gz /tmp/wgpu.zip; \
    ln -s "$(find /opt/blood -type f -name blood -perm -u+x | head -1)" /usr/local/bin/blood; \
    find /usr/local -name 'w*gpu*'; blood --version
RUN apt-get update && apt-get install -y --no-install-recommends git gstreamer1.0-tools rpm patchelf && rm -rf /var/lib/apt/lists/*
WORKDIR /work
