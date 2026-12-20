package com.star1xr.dsubridge;

interface IRemoteBridge {
    void destroy() = 16777114;
    String ping() = 1;
    String stage(in byte[] binary) = 2;
    String start(in String[] args) = 3;
    String stop() = 4;
    boolean isRunning() = 5;
    String readLog(int maxBytes) = 6;
}
