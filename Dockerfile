ARG ARCH=aarch64
ARG VERSION=12.10.0
ARG UBUNTU_VERSION=24.04
ARG REPO=axisecp
ARG SDK=acap-native-sdk

FROM $REPO/$SDK:$VERSION-$ARCH-ubuntu$UBUNTU_VERSION as sdk

WORKDIR /opt/app
COPY ./app .

# AXIS OS sends no caching rules with the .js and .css files, so after an update a
# browser could go on using those of the version before. The pages therefore ask
# for them with a fingerprint of the page files behind the name.
RUN v=$(find /opt/app/html -type f | LC_ALL=C sort | xargs cat | md5sum | cut -c1-8) && \
    find /opt/app/html -name '*.html' -exec sed -i -E "s/((href|src)=\"[^\":?#]+\.(js|css))\"/\1?v=$v\"/g" {} + && \
    grep -rqF "?v=$v" /opt/app/html

RUN . /opt/axis/acapsdk/environment-setup* && acap-build . && \
    for eap in *.eap; do \
        mkdir -p /tmp/eaptmp && \
        tar xzf "$eap" -C /tmp/eaptmp && \
        cp -r settings /tmp/eaptmp/ && \
        tar czf "$eap" -C /tmp/eaptmp --transform 's|^\./||' . && \
        rm -rf /tmp/eaptmp; \
    done
