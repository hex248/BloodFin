# what it takes to build bloodfin on an older debian or ubuntu, so the result runs on newer ones too.
ARG base
FROM $base
ARG codename
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl git gnupg \
    && curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key | gpg --dearmor -o /usr/share/keyrings/llvm.gpg \
    && echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] https://apt.llvm.org/$codename/ llvm-toolchain-$codename-19 main" > /etc/apt/sources.list.d/llvm.list \
    && apt-get update && apt-get install -y --no-install-recommends \
    clang-19 libclang1-19 lld-19 libclang-rt-19-dev libc6-dev libstdc++-12-dev binutils dpkg-dev fakeroot file patch pkg-config desktop-file-utils \
    libmpv-dev libcurl4-openssl-dev libsecret-1-dev libglib2.0-dev libwayland-dev libegl-dev libgl-dev libxkbcommon-dev \
    libxcb1-dev libxcb-randr0-dev libharfbuzz-dev libfontconfig-dev libfreetype-dev libdbus-1-dev \
    && ln -s /usr/bin/clang-19 /usr/local/bin/clang && ln -s clang /usr/local/bin/cc && ln -s /usr/bin/ld.lld-19 /usr/local/bin/ld.lld
RUN curl -fsSL https://sh.rustup.rs -o /tmp/rustup.sh \
    && RUSTUP_HOME=/opt/rust CARGO_HOME=/opt/rust sh /tmp/rustup.sh -y --no-modify-path --profile minimal --default-toolchain 1.93.1
ENV RUSTUP_HOME=/opt/rust CARGO_HOME=/opt/rust
ARG blood
RUN curl -fsSL "https://raw.githubusercontent.com/anomalyco/blood/v$blood/tools/install/install.sh" -o /tmp/install.sh \
    && HOME=/opt/blood sh /tmp/install.sh --version "$blood" && chmod -R a+rwX /opt/blood
ENV HOME=/opt/blood PATH=/opt/blood/.blood/bin:/opt/rust/bin:/usr/local/bin:/usr/bin:/bin
