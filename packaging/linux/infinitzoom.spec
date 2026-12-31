Name: infinitzoom
Version: %{app_version}
Release: 1
Summary: Canvas for making videos and live streams
License: MIT AND OFL-1.1
Requires: gstreamer1-plugins-base, gstreamer1-plugins-good
Recommends: gstreamer1-plugins-ugly-free, gstreamer1-plugins-bad-free, glib-networking, gstreamer1-plugin-openh264, gstreamer1-plugin-libav, pipewire-gstreamer, mesa-vulkan-drivers
%global __provides_exclude ^libwgpu_native.*$
%global __requires_exclude ^libwgpu_native.*$
%global debug_package %{nil}
%global __strip /bin/true
%global _build_id_links none

%description
Put images, videos, PDFs, websites, HTML designs, code and notes on one big
board, then click anything to fly to it while you record.

%install
mkdir -p %{buildroot}
cp -a %{staged}/usr %{buildroot}/

%files
/usr/bin/infinitzoom
/usr/lib/infinitzoom
/usr/share/applications/infinitzoom.desktop
/usr/share/icons/hicolor/*/apps/infinitzoom.png
