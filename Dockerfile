FROM debian:bookworm-slim AS build
RUN apt-get update \
    && apt-get install -y --no-install-recommends g++-mingw-w64-x86-64-posix \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY main.cpp memory.cpp memory.h utils.cpp utils.h ./
RUN mkdir -p /out \
    && x86_64-w64-mingw32-g++-posix -std=c++20 -O2 \
       -DUNICODE -D_UNICODE -DNOMINMAX -D_WIN32_WINNT=0x0A00 \
       -static -static-libgcc -static-libstdc++ \
       main.cpp memory.cpp utils.cpp -o /out/ShadowPlay_Patcher.exe \
       -lshell32 -lole32 -luuid -luser32
FROM scratch AS output
COPY --from=build /out/ShadowPlay_Patcher.exe /
