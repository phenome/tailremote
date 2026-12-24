FROM archlinux:base-devel@sha256:754e5935939a70ad97ee24578ecab61bd0d04575d9d6ad0a4063bda57c825d36
RUN pacman -Syu --noconfirm --needed \
    chromium cmake go gtk3 jansson libei libpipewire ninja nodejs npm openh264 \
    python sway ttf-dejavu wayland-protocols x264 xkeyboard-config && \
    npm install --prefix /opt/web --no-audit --no-fund playwright-core@1.66.1 && \
    useradd -m -u 1000 builder
USER builder
