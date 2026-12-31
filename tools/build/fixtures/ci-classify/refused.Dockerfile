# Not an image anyone builds: inputs written in forms ci-classify.py does not
# read. cases.txt names this file under @refused, and every COPY, ADD and RUN
# here must be refused.
FROM scratch AS bakes
ARG SOURCE=fixture/variable.bin
COPY ${SOURCE} /tmp/
COPY fixture/$SOURCE /tmp/
COPY "fixture/quoted.bin" /tmp/
COPY 'fixture/single.bin' /tmp/
COPY fixture/escaped\*.bin /tmp/
COPY fixture/class[ab].bin /tmp/
COPY ["fixture/variable/${SOURCE}", "/tmp/"]
COPY [1, "/tmp/"]
COPY fixture/../../outside.bin /tmp/
# hadolint ignore=DL3020
ADD ${SOURCE} /tmp/
ONBUILD COPY ${SOURCE} /tmp/
RUN --mount=type=bind,target=/src true
RUN --mount=target=/src true
RUN --mount=type=cache,target=/var/cache/fixture \
    --mount=type=bind,source=fixture/mounted.bin,target=/tmp/mounted.bin \
    true
# A here-document that is not a word of its own with a plain name, one after
# ONBUILD and one in a RUN. Their bodies are read as lines of no known
# instruction.
COPY <<END.txt /tmp/inline.txt
inline
END.txt

COPY 3<<END /tmp/inline.txt

ONBUILD COPY <<END /tmp/inline.txt
inline
END

RUN <<END
true
END
