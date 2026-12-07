FROM debian:bookworm-slim

WORKDIR /opt

ENV ARM_COMPILER_VERSION=14.3.rel1
ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update -y && \
    apt-get install -y --no-install-recommends \
        build-essential \
        ca-certificates \
        git \
        xz-utils \
        wget \
        make \
        python3 \
        python3-venv \
        python3-pip \
        xxd && \
    rm -rf /var/lib/apt/lists/*

RUN ARCH=$(uname -m) && \
    wget -O toolchain.tar.xz "https://developer.arm.com/-/media/Files/downloads/gnu/${ARM_COMPILER_VERSION}/binrel/arm-gnu-toolchain-${ARM_COMPILER_VERSION}-${ARCH}-arm-none-eabi.tar.xz" && \
    tar xf toolchain.tar.xz && \
    rm -f toolchain.tar.xz

COPY requirements.txt /opt/requirements.txt

RUN python3 -m venv /opt/venv && \
    /opt/venv/bin/pip install --upgrade pip && \
    /opt/venv/bin/pip install -r /opt/requirements.txt

ENV PATH="/opt/venv/bin:/opt/arm-gnu-toolchain-${ARM_COMPILER_VERSION}-x86_64-arm-none-eabi/bin:${PATH}"

WORKDIR /opt/workdir

CMD ["/bin/bash", "-l"]
