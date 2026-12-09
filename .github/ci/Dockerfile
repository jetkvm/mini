# The image of the Host tests job: espressif/idf:v6.0.2 cut down to what the
# host tests use, with their packages installed. The full image is 9.6 GB,
# most of it ESP-IDF's git history and the Xtensa toolchain; pulling it and
# installing the packages took the job 3 to 8 minutes.
#
# ESP-IDF keeps a git repository of one commit, the pristine v6.0.2 tree with
# its submodules, tagged v6.0.2: the patch tests read files with
# `git show HEAD:<path>` and `git archive HEAD`, and the build applies the
# patches with `git apply`.
#
# The workflow tags the image with a hash of this file, so a change here
# builds a new image.
FROM espressif/idf:v6.0.2 AS idf
SHELL ["/bin/bash", "-c"]
RUN rm -rf /opt/esp/idf/.git /opt/esp/idf/docs /opt/esp/idf/examples \
        /opt/esp/tools/xtensa-esp-elf /opt/esp/tools/xtensa-esp-elf-gdb \
        /opt/esp/tools/qemu-riscv32 /opt/esp/tools/qemu-xtensa \
        /opt/esp/tools/esp32ulp-elf \
    && find /opt/esp/idf -name .git -prune -exec rm -rf {} + \
    && git -C /opt/esp/idf init -q \
    && echo '* -text' > /opt/esp/idf/.git/info/attributes \
    && git -C /opt/esp/idf config gc.auto 0 \
    && git -C /opt/esp/idf add -A -f \
    && git -C /opt/esp/idf -c user.name=ci -c user.email=ci@localhost \
        commit -q -m "ESP-IDF v6.0.2" \
    && git -C /opt/esp/idf tag v6.0.2 \
    && git -C /opt/esp/idf gc -q --prune=now \
    && python3 -c 'import json, sys; p = "/opt/esp/idf-env.json"; e = json.load(open(p)); \
[v.update(targets=["esp32p4"]) for v in e["idfInstalled"].values()]; json.dump(e, open(p, "w"), indent=4)' \
    && . /opt/esp/idf/export.sh > /dev/null \
    && command -v idf.py > /dev/null \
    && python -m pip install --quiet --no-cache-dir pillow pyserial jinja2

FROM ubuntu:24.04
ARG DEBIAN_FRONTEND=noninteractive
# The Ubuntu mirror of GitHub's hosted runners, which reach it when
# archive.ubuntu.com is slow or down.
RUN sed -i 's#http://\(archive\|security\)\.ubuntu\.com#http://azure.archive.ubuntu.com#' \
        /etc/apt/sources.list.d/ubuntu.sources \
    && apt-get update \
    && apt-get install -y --no-install-recommends \
        bison bzip2 ca-certificates ccache check curl flex git gperf lcov \
        libbsd-dev libffi-dev libncurses-dev libusb-1.0-0-dev make \
        ninja-build python3 python3-venv unzip wget xz-utils zip \
        build-essential \
        libssl-dev zlib1g-dev iproute2 jq xorriso genisoimage \
    && rm -rf /var/lib/apt/lists/* \
    && update-alternatives --install /usr/bin/python python /usr/bin/python3 10 \
    && git config --system --add safe.directory '*'
# Ubuntu 24.04 packages Node.js 18; the version here is the one in
# frontend/jetkvm-ui/.nvmrc.
COPY --from=node:22.21.1-bookworm-slim /usr/local/bin/node /usr/local/bin/node
COPY --from=idf /opt/esp /opt/esp
ENV IDF_PATH=/opt/esp/idf IDF_TOOLS_PATH=/opt/esp IDF_GITHUB_ASSETS= \
    IDF_PYTHON_CHECK_CONSTRAINTS=no IDF_CCACHE_ENABLE=1
ENTRYPOINT ["/opt/esp/entrypoint.sh"]
CMD ["/bin/bash"]
