# Reproducible Linux build of the dial firmware (CI + contributors).
#   docker build --platform linux/amd64 -t dialfw-build -f ci/Dockerfile ci
#   docker run --rm --platform linux/amd64 -v "$PWD":/work dialfw-build
# Everything else (SDK, slc, ZAP, Commander, gcc) is fetched by the repo's own
# scripts and pinned in deps.lock; this image only supplies OS packages + mise.
FROM --platform=linux/amd64 ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates curl git git-lfs make python3 unzip xz-utils bzip2 openjdk-21-jdk-headless \
    libgtk-3-0t64 libnss3 libasound2t64 libgbm1 libxss1 xvfb xauth \
 && apt-get clean && rm -rf /var/lib/apt/lists/*
# mise (owns gcc-arm-none-eabi 12.2.Rel1 via mise.toml)
RUN curl -fsSL -o /tmp/mise.tgz https://github.com/jdx/mise/releases/download/v2026.7.5/mise-v2026.7.5-linux-x64.tar.gz \
 && echo "be92da3afb180dc71b3ce6fcaaaf2f393812c9c50e9a64c9cb6706cf28edb486  /tmp/mise.tgz" | sha256sum -c - \
 && tar -xzf /tmp/mise.tgz -C /opt && ln -s /opt/mise/bin/mise /usr/local/bin/mise && rm /tmp/mise.tgz
ENV MISE_YES=1 MISE_TRUSTED_CONFIG_PATHS=/work
# ZAP is an Electron binary; it needs a display (ci/build.sh starts Xvfb) and no sandbox as root
ENV ELECTRON_DISABLE_SANDBOX=1
WORKDIR /work
# The repo is bind-mounted at /work; downloads land in /work/tools and /work/sdk (gitignored).
CMD ["ci/build.sh"]
