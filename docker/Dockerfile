# Compilers for 0xD74 (build.py uses this image). Nothing of Kenwood's and no codec goes into it.
#   TI C6000 code generation tools 8.5.0.LTS: from ti.com, under TI's own licence (build.py asks before the download)
#   Arm GNU Toolchain 14.2.rel1: from developer.arm.com
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl xz-utils make patch python3 python3-pil \
    && rm -rf /var/lib/apt/lists/*
ADD tools.sha256 /tmp/
RUN set -e; cd /tmp; \
    curl -fsSLO https://dr-download.ti.com/software-development/ide-configuration-compiler-or-debugger/MD-vqU2jj6ibH/8.5.0.LTS/ti_cgt_c6000_8.5.0.LTS_linux-x64_installer.bin; \
    curl -fsSLO https://developer.arm.com/-/media/Files/downloads/gnu/14.2.rel1/binrel/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi.tar.xz; \
    sha256sum -c tools.sha256; \
    chmod +x ti_cgt*.bin; ./ti_cgt*.bin --mode unattended --prefix /opt/ti; ln -s /opt/ti/ti-cgt-c6000_8.5.0.LTS /ti; \
    mkdir /opt/arm; tar -xJf arm-gnu-toolchain-*.tar.xz -C /opt/arm --strip-components 1; \
    rm -f ti_cgt*.bin arm-gnu-toolchain-*.tar.xz; /ti/bin/cl6x -version | head -1; ln -s /w/src /src
ENV PATH=/opt/arm/bin:/usr/local/bin:/usr/bin:/bin HOME=/tmp PYTHONDONTWRITEBYTECODE=1 PYTHONWARNINGS=ignore
WORKDIR /w
